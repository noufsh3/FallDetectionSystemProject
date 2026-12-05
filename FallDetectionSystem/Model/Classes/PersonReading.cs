using MvvmHelpers;
using System.Windows.Media;

namespace FallDetectionSystem.Model
{
    /// <summary>
    /// One of the three person slots on the dashboard, filled from the node's
    /// fds/room/&lt;n&gt;/people message. Positions are digital-twin metres (the same
    /// coordinates as room_digital_twin.glb); the node does the tracking and fall logic.
    /// </summary>
    public class PersonReading : ObservableObject
    {
        private static readonly Color[] SlotColors =
        [
            Color.FromRgb(0x45, 0xB7, 0xFF),
            Color.FromRgb(0xB4, 0x8C, 0xFF),
            Color.FromRgb(0xFF, 0xD1, 0x66),
        ];

        public PersonReading(int slot)
        {
            Slot = slot;
            Color = SlotColors[(slot - 1) % SlotColors.Length];
            Brush = Freeze(new SolidColorBrush(Color));
        }

        public int Slot { get; }
        public Color Color { get; }
        public SolidColorBrush Brush { get; }

        public bool IsDetected { get; private set; }
        public int Id { get; private set; }
        /// <summary>"radar", or "weight" when only the couch load cells know the person is there.</summary>
        public string Source { get; private set; } = "radar";
        public double X { get; private set; }
        public double Z { get; private set; }
        public double DistanceMeters { get; private set; }
        public double Speed { get; private set; }
        public double Jerk { get; private set; }
        public double JerkRatio { get; private set; }
        /// <summary>walking, still, on_couch, fall_suspected or fallen.</summary>
        public string State { get; private set; } = "";
        /// <summary>bed, chair_1, chair_2, chair_1_zone, chair_2_zone, door, floor or bed_side.</summary>
        public string ZoneCode { get; private set; } = "";
        public bool Seen { get; private set; }

        public string DisplayName => !IsDetected ? $"Person {Slot}"
            : Source == "weight" ? "Person sitting on the couch" : $"Person #{Id}";
        public string StatusText => !IsDetected ? "Not detected" : StateText(State) + (Seen || Source == "weight" ? "" : " (radar lost them)");
        public string DistanceText => IsDetected ? $"{DistanceMeters:0.00} m" : "—";
        public string PositionText => IsDetected ? $"x {X:0.00} m   z {Z:0.00} m" : "x —   z —";
        public string MotionText => IsDetected ? $"Speed {Speed:0.00} m/s   Jerk {Jerk:0.0} m/s³" : "Speed —   Jerk —";
        public string Zone => IsDetected ? ZoneText(ZoneCode) : "—";
        public SolidColorBrush StateBrush => StateBrushFor(IsDetected ? State : "");
        public bool IsAlarm => IsDetected && State is "fallen" or "fall_suspected";

        public void Update(int id, string source, double x, double z, double dist, double speed, double jerk,
                           double jerkRatio, string state, string zone, bool seen)
        {
            Id = id; Source = source; X = x; Z = z; DistanceMeters = dist; Speed = speed; Jerk = jerk;
            JerkRatio = jerkRatio; State = state; ZoneCode = zone; Seen = seen;
            IsDetected = true;
            OnPropertyChanged(string.Empty);   // everything changed (one notification)
        }

        public void Clear()
        {
            if (!IsDetected)
            {
                return;
            }

            IsDetected = false;
            State = ZoneCode = "";
            OnPropertyChanged(string.Empty);
        }

        public static string StateText(string state) => state switch
        {
            "walking" => "Walking",
            "still" => "Still",
            "on_couch" => "Sitting on the couch",
            "fall_suspected" => "Possible fall",
            "fallen" => "FALLEN",
            _ => state,
        };

        public static string ZoneText(string zone) => zone switch
        {
            "bed" => "On the couch",
            "bed_side" => "Beside the bed",
            "door" => "At the door",
            "floor" => "Open floor",
            _ when zone.EndsWith("_zone") => $"Fall zone by {Pretty(zone[..^5])}",
            _ when zone.StartsWith("chair_") => $"At {Pretty(zone)}",
            _ => zone,
        };

        private static string Pretty(string chair) => chair.Replace('_', ' ');

        public static SolidColorBrush StateBrushFor(string state) => state switch
        {
            "walking" => WalkingBrush,
            "still" or "on_couch" => StillBrush,
            "fall_suspected" => SuspectBrush,
            "fallen" => FallenBrush,
            _ => IdleBrush,
        };

        public static Color StateColor(string state) => StateBrushFor(state).Color;

        private static readonly SolidColorBrush WalkingBrush = Freeze(new SolidColorBrush(Color.FromRgb(0x43, 0xE6, 0xA0)));
        private static readonly SolidColorBrush StillBrush = Freeze(new SolidColorBrush(Color.FromRgb(0x45, 0xB7, 0xFF)));
        private static readonly SolidColorBrush SuspectBrush = Freeze(new SolidColorBrush(Color.FromRgb(0xFF, 0xB0, 0x3A)));
        private static readonly SolidColorBrush FallenBrush = Freeze(new SolidColorBrush(Color.FromRgb(0xFF, 0x38, 0x55)));
        private static readonly SolidColorBrush IdleBrush = Freeze(new SolidColorBrush(Color.FromRgb(0x8E, 0xA3, 0xBA)));

        private static SolidColorBrush Freeze(SolidColorBrush b)
        {
            b.Freeze();
            return b;
        }
    }
}
