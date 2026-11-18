using FallDetectionSystem.ViewModel;
using System.Text;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Navigation;
using System.Windows.Shapes;

namespace FallDetectionSystem
{
    /// <summary>
    /// Interaction logic for MainWindow.xaml
    /// </summary>
    public partial class MainWindow : Window
    {
        MainWindowVM MainWindowVM = new MainWindowVM();
        public MainWindow()
        {
            InitializeComponent();
            DataContext = MainWindowVM;
        }


        private void CloseRoomDetails_Click(object sender, RoutedEventArgs e)
        {
            RoomDetailsPanel.Visibility = Visibility.Collapsed;
            DetailsColumn.Width = new GridLength(0);
            leftPanel.Width = 1500;

        }

        private void OpenRoomDetails()
        {
            DetailsColumn.Width = new GridLength(550);
            RoomDetailsPanel.Visibility = Visibility.Visible;
        }

        private void Button_Click(object sender, RoutedEventArgs e)
        {
            DetailsColumn.Width = new GridLength(550);
            RoomDetailsPanel.Visibility = Visibility.Visible;
            DetailsColumn.Width = new GridLength(650);
            leftPanel.Width = 850;
        }

        protected override async void OnClosed(EventArgs e)
        {
            await MainWindowVM.ShutdownAsync();

            base.OnClosed(e);
        }
    }
}