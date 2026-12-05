using FallDetectionSystem.Model;
using FallDetectionSystem.Services;
using MvvmHelpers;
using ObservableCollectionModified;
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Diagnostics;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Threading;

namespace FallDetectionSystem.ViewModel
{
    /// <summary>Where the radar is, as reported by the node (twin metres; yaw from +X toward +Z).</summary>
    public sealed record RadarPose(double X, double Z, double YawDegrees, bool FlipX);

    /// <summary>
    /// The subscriber dashboard. The ESP32 node (fds_node) does the tracking and fall
    /// detection and publishes the results; this view model only displays them:
    ///   fds/room/1000/people  live positions (twin metres), 5 Hz
    ///   fds/room/1000/status  room status (InBed / LeftBed / FallRisk), retained
    ///   fds/room/1000/event   falls, bed exits, ...
    ///   fds/room/1000/online  node online (retained, last will)
    ///   fds/room/1000/node    node health: IP, Wi-Fi, radar / HX711 (retained)
    ///   fds/room/1000/reply   answers to commands sent on fds/room/1000/cmd
    /// </summary>
    public class MainWindowVM : BaseViewModel
    {
        public const int LiveRoomNumber = 1000;
        private static readonly string TopicPrefix = $"fds/room/{LiveRoomNumber}/";

        /// <summary>People older than this (no .../people message) are hidden.</summary>
        private static readonly TimeSpan PeopleStaleAfter = TimeSpan.FromSeconds(2);

        public ObservableObjectCollectionModified<RoomStatus> Rooms { get; set; } = null!;
        public ObservableObjectCollectionModified<Event> Events { get; set; } = null!;
        private readonly MqttSubscriberService _subscriber;
        private readonly DispatcherTimer _statusTimer;
        private DateTime _lastPeople = DateTime.MinValue;

        /// <summary>Room 1000 is the only room wired to real sensors.</summary>
        public RoomStatus LiveRoom { get; private set; } = null!;

        /// <summary>Up to three people from the node (the RD-03D tracks at most three).</summary>
        public ObservableCollection<PersonReading> People { get; } =
            [new PersonReading(1), new PersonReading(2), new PersonReading(3)];

        public MainWindowVM()
        {
            InitCollections();
            GetData();
            _subscriber = new MqttSubscriberService();
            _subscriber.MessageReceived += OnMessageReceived;
            _ = _subscriber.ConnectAsync();

            _statusTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(500) };
            _statusTimer.Tick += (_, _) => RefreshLiveStatus();
            _statusTimer.Start();
        }

        // ------------------------------------------------------------ bindable state

        bool _isLive;
        /// <summary>True while .../people messages are arriving.</summary>
        public bool IsLive { get => _isLive; private set => SetProperty(ref _isLive, value); }

        bool _isBrokerConnected;
        public bool IsBrokerConnected
        {
            get => _isBrokerConnected;
            private set => SetProperty(ref _isBrokerConnected, value, onChanged: () => OnPropertyChanged(nameof(BrokerStatusText)));
        }
        public string BrokerStatusText => IsBrokerConnected
            ? $"Broker connected ({_subscriber.BrokerAddress})"
            : $"Broker offline ({_subscriber.BrokerAddress})";
        public string BrokerAddress => _subscriber.BrokerAddress;
        public string ClientId => _subscriber.ClientId;

        bool? _nodeOnline;
        public bool? NodeOnline
        {
            get => _nodeOnline;
            private set => SetProperty(ref _nodeOnline, value, onChanged: () => OnPropertyChanged(nameof(NodeStatusText)));
        }
        public string NodeStatusText => NodeOnline switch
        {
            true => "ESP32 node online",
            false => "ESP32 node OFFLINE",
            null => "ESP32 node: no news yet",
        };

        string _lastUpdateText = "No data yet";
        public string LastUpdateText { get => _lastUpdateText; private set => SetProperty(ref _lastUpdateText, value); }

        string _peopleSummary = "Waiting for the ESP32 node";
        public string PeopleSummary { get => _peopleSummary; private set => SetProperty(ref _peopleSummary, value); }

        string _bedLoadText = "";
        /// <summary>Couch load from the node (calibrated kg), e.g. "71.8 kg · occupied".</summary>
        public string BedLoadText { get => _bedLoadText; private set => SetProperty(ref _bedLoadText, value); }

        string _roomStatusText = "Waiting for the node's room status";
        public string RoomStatusText { get => _roomStatusText; private set => SetProperty(ref _roomStatusText, value); }

        bool _isFallRisk;
        public bool IsFallRisk { get => _isFallRisk; private set => SetProperty(ref _isFallRisk, value); }

        string _fallReason = "";
        /// <summary>Why the node raised the last fall, for the full-screen alarm.</summary>
        public string FallReason { get => _fallReason; private set => SetProperty(ref _fallReason, value); }

        string _fallTimeText = "";
        public string FallTimeText { get => _fallTimeText; private set => SetProperty(ref _fallTimeText, value); }

        string _checkText = "";
        /// <summary>Countdown while the node checks a possible fall.</summary>
        public string CheckText { get => _checkText; private set => SetProperty(ref _checkText, value); }

        bool _isChecking;
        public bool IsChecking { get => _isChecking; private set => SetProperty(ref _isChecking, value); }

        bool _attention;
        public bool Attention { get => _attention; private set => SetProperty(ref _attention, value); }

        RadarPose? _radarPose;
        /// <summary>Where the node says the radar is mounted (from .../people).</summary>
        public RadarPose? RadarPose { get => _radarPose; private set => SetProperty(ref _radarPose, value); }

        string _nodeInfoText = "No node health message yet";
        public string NodeInfoText { get => _nodeInfoText; private set => SetProperty(ref _nodeInfoText, value); }

        string? _publisherDashboardUrl;
        /// <summary>http://&lt;node IP&gt;/ - the publisher dashboard served by the ESP32.</summary>
        public string? PublisherDashboardUrl { get => _publisherDashboardUrl; private set => SetProperty(ref _publisherDashboardUrl, value); }

        string _lastReply = "";
        public string LastReply { get => _lastReply; private set => SetProperty(ref _lastReply, value); }

        // ------------------------------------------------------------------- MQTT in

        private void OnMessageReceived(string topic, string payload)
        {
            Application.Current.Dispatcher.BeginInvoke(new Action(() => ProcessMqttMessage(topic, payload)));
        }

        private void ProcessMqttMessage(string topic, string payload)
        {
            if (!topic.StartsWith(TopicPrefix, StringComparison.Ordinal))
            {
                return;
            }

            LastUpdateText = DateTime.Now.ToString("MMM dd, yyyy HH:mm:ss");
            try
            {
                switch (topic[TopicPrefix.Length..])
                {
                    case "people": ProcessPeople(payload); break;
                    case "status": ProcessStatus(payload); break;
                    case "event": ProcessEvent(payload); break;
                    case "online": NodeOnline = payload.Trim() == "1"; break;
                    case "node": ProcessNode(payload); break;
                    case "reply": LastReply = $"{DateTime.Now:HH:mm:ss}  {payload}"; break;
                }
            }
            catch (Exception ex) when (ex is JsonException or KeyNotFoundException or InvalidOperationException or FormatException)
            {
                Debug.WriteLine($"[MQTT] Ignoring malformed {topic}: {ex.Message}");
            }
        }

        // couch centre in twin metres (fds_node config.h: x 2.00-2.90, z 1.15-2.20)
        private const double CouchX = 2.45, CouchZ = 1.675;
        private bool _couchOccupied;

        private void ProcessPeople(string payload)
        {
            using var doc = JsonDocument.Parse(payload);
            var root = doc.RootElement;
            _lastPeople = DateTime.Now;
            IsLive = true;
            NodeOnline ??= true;

            var list = root.GetProperty("people").EnumerateArray()
                .Select(p => new
                {
                    Id = p.GetProperty("id").GetInt32(),
                    Src = Str(p, "src", "radar"),
                    X = p.GetProperty("x").GetDouble(),
                    Z = p.GetProperty("z").GetDouble(),
                    Dist = Num(p, "dist"),
                    Speed = Num(p, "speed"),
                    Jerk = Num(p, "jerk"),
                    Ratio = Num(p, "jerk_ratio"),
                    State = Str(p, "state", ""),
                    Zone = Str(p, "zone", ""),
                    Check = Num(p, "check_s"),
                    Seen = !p.TryGetProperty("seen", out var s) || s.ValueKind == JsonValueKind.True,
                })
                // a fall always gets a slot; then people the radar sees, then the couch person
                .OrderBy(p => p.State == "fallen" ? 0 : p.State == "fall_suspected" ? 1 : 2)
                .ThenBy(p => p.Src == "weight" ? 1 : 0)
                .ThenBy(p => p.Id)
                .Take(People.Count)
                .ToList();

            // Couch weight above 0 kg: the couch is occupied and the person is sitting on it.
            var couchKg = root.TryGetProperty("couch", out var c0) ? Num(c0, "kg") : 0;
            _couchOccupied = couchKg > 0;
            if (_couchOccupied)
            {
                var dist = RadarPose is { } rp ? Math.Sqrt(Math.Pow(CouchX - rp.X, 2) + Math.Pow(CouchZ - rp.Z, 2)) : 0;
                var sitter = list.FirstOrDefault(p => p.State is not ("fallen" or "fall_suspected" or "walking"));
                if (sitter != null)
                {
                    list[list.IndexOf(sitter)] = sitter with { State = "on_couch", Zone = "bed", X = CouchX, Z = CouchZ, Dist = dist, Speed = 0 };
                }
                else if (list.Count < People.Count && !list.Any(p => p.State == "fallen"))
                {
                    list.Add(new { Id = 0, Src = "weight", X = CouchX, Z = CouchZ, Dist = dist, Speed = 0.0, Jerk = 0.0, Ratio = 0.0,
                                   State = "on_couch", Zone = "bed", Check = 0.0, Seen = false });
                }
            }
            if (LiveRoom.CurrentBedStatus != Status.FallRisk)
            {
                LiveRoom.CurrentBedStatus = _couchOccupied ? Status.InBed : Status.LeftBed;
            }

            for (var i = 0; i < People.Count; i++)
            {
                if (i < list.Count)
                {
                    var p = list[i];
                    People[i].Update(p.Id, p.Src, p.X, p.Z, p.Dist, p.Speed, p.Jerk, p.Ratio, p.State, p.Zone, p.Seen);
                }
                else
                {
                    People[i].Clear();
                }
            }

            var checking = list.FirstOrDefault(p => p.State == "fall_suspected");
            IsChecking = checking != null;
            CheckText = checking is { Check: > 0 }
                ? $"Person stopped or disappeared. Checking for movement: {Math.Ceiling(checking.Check):0} s"
                : "Checking a possible fall";
            var down = list.FirstOrDefault(p => p.State == "fallen");
            if (down != null)
            {
                RaiseFall($"Room {LiveRoomNumber}, x {down.X:0.0} m, z {down.Z:0.0} m");
            }

            PeopleSummary = list.Count switch
            {
                0 => "Nobody detected",
                1 => "1 person in the room",
                var n => $"{n} people in the room",
            };

            if (root.TryGetProperty("couch", out var couch))
            {
                BedLoadText = $"{Num(couch, "kg"):0.00} kg · {(_couchOccupied ? "occupied, someone sitting" : "empty")}";
            }

            if (root.TryGetProperty("radar", out var radar))
            {
                var pose = new RadarPose(Num(radar, "x"), Num(radar, "z"), Num(radar, "yaw"),
                    radar.TryGetProperty("flip_x", out var f) && f.ValueKind == JsonValueKind.Number && f.GetInt32() != 0);
                if (pose != RadarPose)
                {
                    RadarPose = pose;
                }
            }
        }

        private void ProcessStatus(string payload)
        {
            using var doc = JsonDocument.Parse(payload);
            var root = doc.RootElement;
            NodeOnline ??= true;
            if (Enum.TryParse<Status>(Str(root, "CurrentBedStatus", ""), out var status))
            {
                // the couch weight decides InBed / LeftBed here; a fall from the node always wins
                LiveRoom.CurrentBedStatus = status == Status.FallRisk ? status : _couchOccupied ? Status.InBed : Status.LeftBed;
            }
            LiveRoom.Velocity = Num(root, "Velocity");
            LiveRoom.Jerk = Num(root, "Jerk");
            Attention = root.TryGetProperty("attention", out var a) && a.ValueKind == JsonValueKind.True;
            var fall = LiveRoom.CurrentBedStatus == Status.FallRisk;
            if (fall)
            {
                RaiseFall($"Room {LiveRoomNumber}");
            }
            else
            {
                IsFallRisk = false;
                FallReason = "";
            }

            RoomStatusText = LiveRoom.CurrentBedStatus switch
            {
                Status.FallRisk => "FALL DETECTED – check the patient, then acknowledge",
                Status.InBed => "Couch occupied, patient sitting",
                _ => "Couch empty",
            } + (Attention ? " · checking a possible fall…" : "")
              + $" · couch {Num(root, "couch_kg"):0.00} kg";
        }

        /// <summary>Shows the alarm. Only a status message without FallRisk (after "ack") ends it.</summary>
        private void RaiseFall(string place)
        {
            if (IsFallRisk)
            {
                return;
            }
            if (FallReason.Length == 0)
            {
                FallReason = "The node reported a fall";
            }
            FallTimeText = $"{place}  ·  {DateTime.Now:HH:mm:ss}  ·  Check the patient now";
            IsFallRisk = true;
        }

        private void ProcessEvent(string payload)
        {
            using var doc = JsonDocument.Parse(payload);
            var root = doc.RootElement;
            var eventStatus = Str(root, "EventStatus", "Resolved") == "Active" ? EventStatus.Active : EventStatus.Resolved;
            Enum.TryParse<Status>(Str(root, "CurrentBedStatus", ""), out var status);
            var details = Str(root, "Details", Str(root, "type", "event"));
            if (Str(root, "type", "") == "fall")
            {
                FallReason = details;
            }
            Events.ObservableList.Insert(0, new Event(LiveRoomNumber, details, eventStatus, DateTime.Now, status));
        }

        private void ProcessNode(string payload)
        {
            using var doc = JsonDocument.Parse(payload);
            var r = doc.RootElement;
            NodeOnline ??= true;
            var ip = Str(r, "ip", "");
            PublisherDashboardUrl = string.IsNullOrEmpty(ip) ? null : $"http://{ip}/";
            var radarOk = r.TryGetProperty("radar_ok", out var ro) && ro.ValueKind == JsonValueKind.True;
            var hxOk = r.TryGetProperty("hx711_ok", out var ho) && ho.ValueKind == JsonValueKind.True;
            NodeInfoText =
                $"IP {(string.IsNullOrEmpty(ip) ? "–" : ip)} · Wi-Fi {Num(r, "rssi"):0} dBm · up {TimeSpan.FromSeconds(Num(r, "uptime_s")):d\\.hh\\:mm\\:ss}\n" +
                $"RD-03D {(radarOk ? $"OK ({Num(r, "radar_fps"):0.0} frames/s)" : "NO FRAMES")} · " +
                $"HX711 {(hxOk ? "OK" : "NOT ANSWERING")} · tracking up to {Num(r, "max_people"):0} people · {Str(r, "fw", "")}";
        }

        private static double Num(JsonElement e, string name) =>
            e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.Number ? v.GetDouble() : 0;

        private static string Str(JsonElement e, string name, string fallback) =>
            e.TryGetProperty(name, out var v) && v.ValueKind == JsonValueKind.String ? v.GetString() ?? fallback : fallback;

        // ------------------------------------------------------------------ MQTT out

        /// <summary>Sends a command to the node (ack, tare, cal 20, people 2, ...).</summary>
        public async Task<bool> SendCommandAsync(string command)
        {
            var ok = await _subscriber.PublishAsync(TopicPrefix + "cmd", command);
            LastReply = ok ? $"{DateTime.Now:HH:mm:ss}  sent \"{command}\", waiting for the node's reply…"
                           : "Not connected to the broker – command not sent";
            return ok;
        }

        private void RefreshLiveStatus()
        {
            IsBrokerConnected = _subscriber.IsConnected;
            if (IsLive && DateTime.Now - _lastPeople > PeopleStaleAfter)
            {
                IsLive = false;
                foreach (var person in People)
                {
                    person.Clear();
                }
                IsChecking = false;
                PeopleSummary = NodeOnline == false ? "ESP32 node offline" : "No live data from the node";
            }
        }

        public async Task ShutdownAsync()
        {
            _statusTimer.Stop();
            await _subscriber.DisconnectAsync();
        }

        // --------------------------------------------------------------- placeholders

        void InitCollections()
        {
            Rooms = new();
            Events = new();
        }

        void GetData()
        {
            // Room 1000 is live; the other rooms are placeholders until they get sensors.
            LiveRoom = new RoomStatus(LiveRoomNumber, 0, 0, Status.InBed, 1, isLive: true);
            Rooms.ObservableList.Add(LiveRoom);
            Rooms.ObservableList.Add(new RoomStatus(1001, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1002, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1003, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1004, 0, 0, Status.LeftBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1005, 0, 0, Status.FallRisk, 1));
            Rooms.ObservableList.Add(new RoomStatus(1006, 0, 0, Status.InBed, 1));
            for (var i = 0; i < 23; i++)
            {
                Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            }
            Events.ObservableList.Add(new Event(1007, "High jerk near door", EventStatus.Active, DateTime.Now, Status.FallRisk));
            Events.ObservableList.Add(new Event(1003, "Bed unoccupied", EventStatus.Active, DateTime.Now, Status.LeftBed));
            Events.ObservableList.Add(new Event(1007, "Sudden drop in height and high jerk", EventStatus.Resolved, DateTime.Now, Status.FallRisk));
            Events.ObservableList.Add(new Event(1007, "Patient returned to bed", EventStatus.Resolved, DateTime.Now, Status.InBed));
            Events.ObservableList.Add(new Event(1007, "Patient returned to bed", EventStatus.Resolved, DateTime.Now, Status.InBed));
            Events.ObservableList.Add(new Event(1007, "Patient returned to bed", EventStatus.Resolved, DateTime.Now, Status.InBed));
            Events.ObservableList.Add(new Event(1007, "Patient returned to bed", EventStatus.Resolved, DateTime.Now, Status.InBed));
        }
    }
}
