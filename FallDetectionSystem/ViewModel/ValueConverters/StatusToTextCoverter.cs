using FallDetectionSystem.Model;
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Data;

namespace FallDetectionSystem.ViewModel.ValueConverters
{

    public class StatusToTextConverter : IValueConverter
    {
        public object Convert(object value, Type targetType,
                              object parameter, CultureInfo culture)
        {
            if (value is not Status status)
                return string.Empty;

            return status switch
            {
                Status.InBed => "Back in Bed",
                Status.LeftBed => "Patient Left Bed",
                Status.FallRisk => "Fall Risk Detected",
                _ => status.ToString()
            };
        }

        public object ConvertBack(object value, Type targetType,
                                  object parameter, CultureInfo culture)
        {
            throw new NotImplementedException();
        }
    }

}
