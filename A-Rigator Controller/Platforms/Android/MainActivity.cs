using Android;
using Android.App;
using Android.Bluetooth;
using Android.Content;
using Android.Content.PM;
using Android.OS;
using AndroidX.Core.Content;
using AndroidX.Core.App;
using AndroidX.Core.View;

namespace A_Rigator_Controller
{
    [Activity(Theme = "@style/Maui.SplashTheme", MainLauncher = true, LaunchMode = LaunchMode.SingleTop, ConfigurationChanges = ConfigChanges.ScreenSize | ConfigChanges.Orientation | ConfigChanges.UiMode | ConfigChanges.ScreenLayout | ConfigChanges.SmallestScreenSize | ConfigChanges.Density)]
    public class MainActivity : MauiAppCompatActivity
    {
        private BluetoothStateReceiver? _bluetoothReceiver;
        private bool _receiverRegistered;

        protected override void OnCreate(Bundle? savedInstanceState)
        {
            base.OnCreate(savedInstanceState);
            RequestRobotNotificationPermission();

            if (Window is { } window)
            {
                if (!OperatingSystem.IsAndroidVersionAtLeast(35))
                {
                    window.SetStatusBarColor(Android.Graphics.Color.White);
                }

                new WindowInsetsControllerCompat(window, window.DecorView).AppearanceLightStatusBars = true;
            }
        }

        private void RequestRobotNotificationPermission()
        {
            if (!OperatingSystem.IsAndroidVersionAtLeast(33))
                return;

            if (ContextCompat.CheckSelfPermission(this, Manifest.Permission.PostNotifications) != Permission.Granted)
                ActivityCompat.RequestPermissions(this,
                    new[] { Manifest.Permission.PostNotifications }, 1002);
        }

        protected override void OnResume()
        {
            base.OnResume();
            RegisterBluetoothStateReceiver();
            PublishCurrentBluetoothState();
        }

        protected override void OnPause()
        {
            UnregisterBluetoothStateReceiver();
            base.OnPause();
        }

        private void RegisterBluetoothStateReceiver()
        {
            if (_receiverRegistered)
                return;

            _bluetoothReceiver ??= new BluetoothStateReceiver(enabled =>
                PublishBluetoothState(enabled));

            var filter = new IntentFilter(BluetoothAdapter.ActionStateChanged);
            if (OperatingSystem.IsAndroidVersionAtLeast(33))
                RegisterReceiver(_bluetoothReceiver, filter, ReceiverFlags.NotExported);
            else
#pragma warning disable CA1422
                RegisterReceiver(_bluetoothReceiver, filter);
#pragma warning restore CA1422

            _receiverRegistered = true;
        }

        private void UnregisterBluetoothStateReceiver()
        {
            if (!_receiverRegistered || _bluetoothReceiver is null)
                return;

            UnregisterReceiver(_bluetoothReceiver);
            _receiverRegistered = false;
        }

        private void PublishCurrentBluetoothState()
        {
            try
            {
                if (OperatingSystem.IsAndroidVersionAtLeast(31) &&
                    ContextCompat.CheckSelfPermission(this, Manifest.Permission.BluetoothConnect) != Permission.Granted)
                    return;

                var adapter = BluetoothAdapter.DefaultAdapter;
                if (adapter is not null)
                    PublishBluetoothState(adapter.IsEnabled, promptAgain: true);
            }
            catch (Java.Lang.SecurityException ex)
            {
                Android.Util.Log.Warn("ARigatorBluetooth", $"Bluetooth state is not readable yet: {ex.Message}");
            }
        }

        private void PublishBluetoothState(bool enabled, bool promptAgain = false)
        {
            MainThread.BeginInvokeOnMainThread(async () =>
            {
                try
                {
                    if (Microsoft.Maui.Controls.Application.Current?.Windows.FirstOrDefault()?.Page is AppShell shell)
                        await shell.HandleBluetoothStateChangedAsync(enabled, promptAgain);
                }
                catch (Exception ex)
                {
                    Android.Util.Log.Warn("ARigatorBluetooth", $"Could not notify the app about Bluetooth state: {ex.Message}");
                }
            });
        }

        private sealed class BluetoothStateReceiver : BroadcastReceiver
        {
            private readonly Action<bool> _onStateChanged;

            public BluetoothStateReceiver(Action<bool> onStateChanged)
            {
                _onStateChanged = onStateChanged;
            }

            public override void OnReceive(Context? context, Intent? intent)
            {
                if (intent?.Action != BluetoothAdapter.ActionStateChanged)
                    return;

                var state = (State)intent.GetIntExtra(BluetoothAdapter.ExtraState, -1);
                if (state == State.Off || state == State.TurningOff)
                    _onStateChanged(false);
                else if (state == State.On)
                    _onStateChanged(true);
            }
        }
    }
}
