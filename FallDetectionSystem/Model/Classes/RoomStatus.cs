using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using MvvmHelpers;


namespace FallDetectionSystem.Model
{
    public enum Status
    {
        InBed,
        LeftBed,
        FallRisk
    }
    public class RoomStatus : ObservableObject
    {

        double _roomNumber;
        public double RoomNumber
        {
            get => _roomNumber;
            set => SetProperty(ref _roomNumber, value);
        }
        double _velocity;
        public double Velocity
        {
            get => _velocity;
            set => SetProperty(ref _velocity, value);
        }
        double _jerk;
        public double Jerk
        {
            get => _jerk;
            set => SetProperty(ref _jerk, value);
        }
        double _floor;
        public double Floor
        {
            get => _floor;
            set => SetProperty(ref _floor, value);
        }
        Status _currentBedStatus;
        public Status CurrentBedStatus
        {
            get => _currentBedStatus;
            set => SetProperty(ref _currentBedStatus, value);
        }
        bool _isLive;
        /// <summary>True for rooms backed by real sensor data (Room 1000); the rest are placeholders.</summary>
        public bool IsLive
        {
            get => _isLive;
            set => SetProperty(ref _isLive, value);
        }

        public RoomStatus (double roomNumber, double velocity, double jerk, Status status, double floor, bool isLive = false)
        {
            IsLive = isLive;
            RoomNumber = roomNumber;
            Velocity = velocity;
            Jerk = jerk;
            CurrentBedStatus = status;
            Floor = floor;
        }

    }
}
