using FallDetectionSystem.Model;
using FallDetectionSystem.Services;
using MvvmHelpers;
using ObservableCollectionModified;
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Threading;


namespace FallDetectionSystem.ViewModel
{
    public class MainWindowVM : BaseViewModel
    {
        public ObservableObjectCollectionModified<RoomStatus> Rooms { get; set; }
        public ObservableObjectCollectionModified<Event> Events { get; set; }
        private MqttSubscriberService _subscriber;


        public MainWindowVM()
        {
            InitCollections();
            GetData();
            _subscriber = new MqttSubscriberService();

            _subscriber.MessageReceived += OnMessageReceived;

            // Start MQTT automatically.
            _ = InitializeMqttAsync();

        }



        private async Task InitializeMqttAsync()
        {
            Debug.WriteLine("[APP] Initializing MQTT...");

            await _subscriber.ConnectAsync();
        }

        private void OnMessageReceived(
            string topic, string payload)
        {
            Debug.WriteLine("--------------------------------");
            Debug.WriteLine($"Topic: {topic}");
            Debug.WriteLine($"Traffic Value: {payload}");
            Debug.WriteLine("--------------------------------");
        }

        public async Task ShutdownAsync()
        {
            await _subscriber.DisconnectAsync();
        }


        void InitCollections()
        {
            Rooms = new();
            Events = new();
        }
        void GetData()
        {
            // Fill Rooms with dummy data temporarily, then get live data.
            Rooms.ObservableList.Add(new RoomStatus(1000, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1001, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1002, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1003, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1004, 0, 0, Status.LeftBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1005, 0, 0, Status.FallRisk, 1));
            Rooms.ObservableList.Add(new RoomStatus(1006, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
            Rooms.ObservableList.Add(new RoomStatus(1007, 0, 0, Status.InBed, 1));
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
