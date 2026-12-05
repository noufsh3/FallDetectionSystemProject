using FallDetectionSystem.Model;
using FallDetectionSystem.ViewModel;
using System.ComponentModel;
using System.Globalization;
using System.Windows;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;

namespace FallDetectionSystem
{
    /// <summary>
    /// Interaction logic for MainWindow.xaml
    /// </summary>
    public partial class MainWindow : Window
    {
        private readonly MainWindowVM MainWindowVM = new MainWindowVM();
        private readonly DispatcherTimer _clock = new() { Interval = TimeSpan.FromSeconds(1) };
        private GridLength _detailsWidth = new(1.35, GridUnitType.Star);
        private WindowState _stateBeforeFullScreen = WindowState.Maximized;
        private bool _isFullScreen;

        public MainWindow()
        {
            InitializeComponent();
            DataContext = MainWindowVM;

            _clock.Tick += (_, _) => UpdateClock();
            _clock.Start();
            UpdateClock();

            MainWindowVM.PropertyChanged += ViewModel_PropertyChanged;
            UpdateBrokerIndicator();
        }

        private void UpdateClock() => DateText.Text = DateTime.Now.ToString("ddd, dd MMM yyyy  HH:mm");

        private void ViewModel_PropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName == nameof(MainWindowVM.IsBrokerConnected))
            {
                UpdateBrokerIndicator();
            }
        }

        private void UpdateBrokerIndicator() =>
            BrokerDot.Fill = new SolidColorBrush(MainWindowVM.IsBrokerConnected
                ? Color.FromRgb(0x43, 0xE6, 0xA0)
                : Color.FromRgb(0xFF, 0x38, 0x55));

        // ---------------------------------------------------------------- room details panel

        private void CloseRoomDetails_Click(object sender, RoutedEventArgs e)
        {
            if (DetailsColumn.Width.Value > 0)
            {
                _detailsWidth = DetailsColumn.Width;
            }

            RoomDetailsPanel.Visibility = Visibility.Collapsed;
            DetailsSplitter.Visibility = Visibility.Collapsed;
            DetailsColumn.MinWidth = 0;
            DetailsColumn.Width = new GridLength(0);
            SplitterColumn.Width = new GridLength(0);
        }

        private void OpenRoomDetails(RoomStatus room)
        {
            RoomDetailsPanel.Visibility = Visibility.Visible;
            DetailsSplitter.Visibility = Visibility.Visible;
            DetailsColumn.MinWidth = 420;
            DetailsColumn.Width = _detailsWidth;
            SplitterColumn.Width = new GridLength(10);

            RoomTitle.Text = $"Room {room.RoomNumber:0}";
            if (room.IsLive)
            {
                NotLiveOverlay.Visibility = Visibility.Collapsed;
            }
            else
            {
                NotLiveText.Text = $"Room {room.RoomNumber:0} has no sensors connected yet.\n" +
                                   "Only Room 1000 streams live RD-03D and HX711 data.";
                NotLiveOverlay.Visibility = Visibility.Visible;
            }
        }

        private void Rooms_PreviewMouseLeftButtonUp(object sender, MouseButtonEventArgs e)
        {
            if (e.OriginalSource is FrameworkElement { DataContext: RoomStatus room })
            {
                OpenRoomDetails(room);
            }
        }

        private void ShowLiveRoom_Click(object sender, RoutedEventArgs e) => OpenRoomDetails(MainWindowVM.LiveRoom);

        private async void AckFall_Click(object sender, RoutedEventArgs e) => await MainWindowVM.SendCommandAsync("ack");

        // ---------------------------------------------------------------- bed weight

        private async void BedZero_Click(object sender, RoutedEventArgs e) =>
            BedMsg.Text = await MainWindowVM.SendCommandAsync("tare")
                ? "Sent. The couch must be empty."
                : "Not connected to the broker.";

        private async void BedCal_Click(object sender, RoutedEventArgs e)
        {
            if (!double.TryParse(BedKg.Text.Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out var kg) || kg <= 0)
            {
                BedMsg.Text = "Type the known weight in kg.";
                return;
            }
            BedMsg.Text = await MainWindowVM.SendCommandAsync(string.Format(CultureInfo.InvariantCulture, "cal {0:0.###}", kg))
                ? "Sent. Set to zero first, then put the known weight on the couch before pressing Calibrate."
                : "Not connected to the broker.";
        }

        // ---------------------------------------------------------------- radar position

        private void RadarEditor_Expanded(object sender, RoutedEventArgs e)
        {
            if (MainWindowVM.RadarPose is { } pose)
            {
                SetRadarBoxes(pose.X, pose.Z, pose.YawDegrees);
                RadarFlip.IsChecked = pose.FlipX;
                RadarMsg.Text = "";
            }
            else
            {
                RadarMsg.Text = "No position from the node yet.";
            }
        }

        private void SetRadarBoxes(double x, double z, double yaw)
        {
            RadarX.Text = x.ToString("0.00", CultureInfo.InvariantCulture);
            RadarZ.Text = z.ToString("0.00", CultureInfo.InvariantCulture);
            RadarYaw.Text = yaw.ToString("0", CultureInfo.InvariantCulture);
        }

        private void RadarPreset_Click(object sender, RoutedEventArgs e)
        {
            var v = ((string)((FrameworkElement)sender).Tag).Split(' ');
            SetRadarBoxes(double.Parse(v[0], CultureInfo.InvariantCulture), double.Parse(v[1], CultureInfo.InvariantCulture),
                double.Parse(v[2], CultureInfo.InvariantCulture));
            RadarMsg.Text = "Press Save radar position to use it.";
        }

        private async void RadarSave_Click(object sender, RoutedEventArgs e)
        {
            static bool Read(string text, out double v) =>
                double.TryParse(text.Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out v);
            if (!Read(RadarX.Text, out var x) || !Read(RadarZ.Text, out var z) || !Read(RadarYaw.Text, out var yaw) ||
                x < -0.5 || x > 3.41 || z < -0.5 || z > 4.05)
            {
                RadarMsg.Text = "Use x 0 to 2.91, z 0 to 3.55, and facing 0 to 360.";
                return;
            }
            var command = string.Format(CultureInfo.InvariantCulture, "radar {0:0.000} {1:0.000} {2:0.0} {3}", x, z, yaw,
                RadarFlip.IsChecked == true ? 1 : 0);
            RadarMsg.Text = await MainWindowVM.SendCommandAsync(command)
                ? "Sent. The radar moves in the twin when the node confirms."
                : "Not connected to the broker.";
        }

        private void Link_RequestNavigate(object sender, System.Windows.Navigation.RequestNavigateEventArgs e)
        {
            if (e.Uri != null)
            {
                System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(e.Uri.AbsoluteUri) { UseShellExecute = true });
            }
            e.Handled = true;
        }

        // ---------------------------------------------------------------- full screen (F11 / Esc)

        private void Window_KeyDown(object sender, KeyEventArgs e)
        {
            if (e.Key == Key.F11)
            {
                SetFullScreen(!_isFullScreen);
                e.Handled = true;
            }
            else if (e.Key == Key.Escape && _isFullScreen)
            {
                SetFullScreen(false);
                e.Handled = true;
            }
        }

        private void SetFullScreen(bool fullScreen)
        {
            if (fullScreen == _isFullScreen)
            {
                return;
            }

            _isFullScreen = fullScreen;
            if (fullScreen)
            {
                _stateBeforeFullScreen = WindowState;
                // Switch to Normal first so the borderless window covers the taskbar when maximised.
                WindowState = WindowState.Normal;
                WindowStyle = WindowStyle.None;
                ResizeMode = ResizeMode.NoResize;
                WindowState = WindowState.Maximized;
            }
            else
            {
                WindowStyle = WindowStyle.SingleBorderWindow;
                ResizeMode = ResizeMode.CanResize;
                WindowState = _stateBeforeFullScreen;
            }
        }

        protected override async void OnClosed(EventArgs e)
        {
            _clock.Stop();
            await MainWindowVM.ShutdownAsync();

            base.OnClosed(e);
        }
    }
}
