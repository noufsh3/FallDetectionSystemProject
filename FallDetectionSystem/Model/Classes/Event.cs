using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using MvvmHelpers;


namespace FallDetectionSystem.Model
{
    public enum EventStatus
    {
        Resolved,
        Active,
    }
    public class Event : ObservableObject
    {

        double _roomNumber;
        public double RoomNumber
        {
            get => _roomNumber;
            set => SetProperty(ref _roomNumber, value);
        }
        string _details;
        public string Details
        {
            get => _details;
            set => SetProperty(ref _details, value);
        }
        EventStatus _eventStatus;
        public EventStatus EventStatus
        {
            get => _eventStatus;
            set => SetProperty(ref _eventStatus, value);
        }
        DateTime _time;
        public DateTime Time
        {
            get => _time;
            set => SetProperty(ref _time, value);
        }
        Status _currentBedStatus;
        public Status CurrentBedStatus
        {
            get => _currentBedStatus;
            set => SetProperty(ref _currentBedStatus, value);
        }
        public Event(double roomNumber, string details, EventStatus eventStatus, DateTime time , Status status)
        {
            RoomNumber = roomNumber;
            CurrentBedStatus = status;
            Details = details;
            EventStatus = eventStatus;
            Time = time;

        }

    }
}
