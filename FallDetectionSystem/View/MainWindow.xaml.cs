using FallDetectionSystem.Model;
using FallDetectionSystem.ViewModel;
using System.ComponentModel;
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
