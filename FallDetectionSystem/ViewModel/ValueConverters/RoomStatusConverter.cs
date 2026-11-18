using FallDetectionSystem.Model;
using System;
using System.Globalization;
using System.Windows.Data;
using System.Windows.Media;


namespace FallDetectionSystem.ViewModel.ValueConverters
{

    public class RoomStatusConverter : IValueConverter
    {
        public object Convert(
            object value,
            Type targetType,
            object parameter,
            CultureInfo culture)
        {
            if (value is not Status status)
                return null;

            string property = parameter?.ToString();

            switch (property)
            {
                case "Background":
                    return new SolidColorBrush(
                        (Color)ColorConverter.ConvertFromString(
                            status switch
                            {
                                Status.InBed => "#102C30",
                                Status.LeftBed => "#30291E",
                                Status.FallRisk => "#321C26",
                                _ => "#102C30"
                            }));

                case "Border":
                    return new SolidColorBrush(
                        (Color)ColorConverter.ConvertFromString(
                            status switch
                            {
                                Status.InBed => "#23424A",
                                Status.LeftBed => "#F3B84D",
                                Status.FallRisk => "#FF4D69",
                                _ => "#23424A"
                            }));

                case "Indicator":
                    return new SolidColorBrush(
                        (Color)ColorConverter.ConvertFromString(
                            status switch
                            {
                                Status.InBed => "#42E6A4",
                                Status.LeftBed => "#FFD166",
                                Status.FallRisk => "#FF526B",
                                _ => "#42E6A4"
                            }));

                case "Text":
                    return status switch
                    {
                            Status.InBed => "In Bed",
                        Status.LeftBed => "Patient Left Bed",
                        Status.FallRisk => "Fall Risk",
                        _ => "Unknown"
                    };

                case "Icon":
                    return status switch
                    {
                        Status.InBed => "\uE80F",
                        Status.LeftBed => "\uE7F8",
                        Status.FallRisk => "\uE7BA",
                        _ => "\uE946"
                    };
            }

            return null;
        }

        public object ConvertBack(
            object value,
            Type targetType,
            object parameter,
            CultureInfo culture)
        {
            throw new NotImplementedException();
        }
    }
}
