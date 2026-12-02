using A_Rigator_Controller.Models;
using A_Rigator_Controller.ViewModels;
using A_Rigator_Controller.Services;

namespace A_Rigator_Controller.Views;

public partial class SettingsPage : ContentPage
{
    private readonly FirmwareSourceUpdateService _firmwareSourceUpdateService;
    private readonly IRobotCommunicationService _robotCommunicationService;
    private readonly IRobotProvisioningService _robotProvisioningService;
    private string _firmwareCommitUrl = string.Empty;
    private CancellationTokenSource? _voltageMonitorCancellation;
    private readonly System.Text.StringBuilder _voltageCliLog = new();

    public SettingsPage(DashboardViewModel viewModel, FirmwareSourceUpdateService firmwareSourceUpdateService, IRobotCommunicationService robotCommunicationService, IRobotProvisioningService robotProvisioningService)
    {
        InitializeComponent();
        BindingContext = viewModel;
        _firmwareSourceUpdateService = firmwareSourceUpdateService;
        _robotCommunicationService = robotCommunicationService;
        _robotProvisioningService = robotProvisioningService;
        Appearing += OnSettingsPageAppearing;
        Disappearing += OnSettingsPageDisappearing;
        Shell.SetTabBarIsVisible(this, false);
        DarkModeSwitch.IsToggled = Application.Current?.UserAppTheme == AppTheme.Dark;
    }


    private void OnToggleDiagnosisClicked(object sender, EventArgs e)
    {
        DiagnosisContent.IsVisible = !DiagnosisContent.IsVisible;
        ToggleDiagnosisButton.Text = DiagnosisContent.IsVisible ? "CLOSE" : "OPEN";
    }

    private void OnSettingsPageDisappearing(object? sender, EventArgs e) => StopVoltageMonitor();

    private async void OnStartVoltageMonitorClicked(object sender, EventArgs e)
    {
        if (_voltageMonitorCancellation is not null) return;
        _voltageMonitorCancellation = new CancellationTokenSource();
        StartVoltageMonitorButton.IsEnabled = false;
        StopVoltageMonitorButton.IsEnabled = true;
        VoltageCliStatusLabel.Text = "Reading live robot telemetry…";
        AppendVoltageCliLine("Voltage monitor started.");
        try
        {
            await RunVoltageMonitorAsync(_voltageMonitorCancellation.Token);
        }
        catch (OperationCanceledException) { }
        finally
        {
            _voltageMonitorCancellation?.Dispose();
            _voltageMonitorCancellation = null;
            StartVoltageMonitorButton.IsEnabled = true;
            StopVoltageMonitorButton.IsEnabled = false;
            VoltageCliStatusLabel.Text = "Voltage monitor stopped.";
        }
    }

    private async Task RunVoltageMonitorAsync(CancellationToken cancellationToken)
    {
        while (!cancellationToken.IsCancellationRequested)
        {
            try
            {
                var status = await _robotCommunicationService.GetStatusAsync(cancellationToken);
                if (status is null)
                {
                    AppendVoltageCliLine("NO DATA | Robot is disconnected or telemetry is unavailable.");
                    VoltageCliStatusLabel.Text = "No robot telemetry received.";
                }
                else if (!status.BatteryVoltageValid || status.BatteryVoltage is not float voltage ||
                         !float.IsFinite(voltage) || voltage <= 0)
                {
                    AppendVoltageCliLine("INVALID | ESP32 battery-voltage reading is unavailable.");
                    VoltageCliStatusLabel.Text = "Robot connected; voltage sensor reading is invalid.";
                }
                else
                {
                    AppendVoltageCliLine($"[{DateTimeOffset.Now:HH:mm:ss}] BATTERY {voltage:F3} V | ADC GPIO 35 | PUMP {(status.PumpIsOn ? "ON" : "OFF")}");
                    VoltageCliStatusLabel.Text = $"Latest reported voltage: {voltage:F3} V";
                }
            }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested) { break; }
            catch (Exception ex)
            {
                AppendVoltageCliLine($"ERROR | {ex.Message}");
                VoltageCliStatusLabel.Text = "Unable to read robot voltage.";
            }
            await Task.Delay(TimeSpan.FromSeconds(1), cancellationToken);
        }
    }

    private async void OnReadVoltageOnceClicked(object sender, EventArgs e)
    {
        ReadVoltageOnceButton.IsEnabled = false;
        try
        {
            var status = await _robotCommunicationService.GetStatusAsync();
            if (status is null || !status.BatteryVoltageValid || status.BatteryVoltage is not float voltage ||
                !float.IsFinite(voltage) || voltage <= 0)
            {
                AppendVoltageCliLine("READ ONCE | No valid battery-voltage telemetry available.");
                VoltageCliStatusLabel.Text = "No valid voltage reading. Check robot connection.";
            }
            else
            {
                AppendVoltageCliLine($"[{DateTimeOffset.Now:HH:mm:ss}] READ ONCE | BATTERY {voltage:F3} V");
                VoltageCliStatusLabel.Text = $"Latest reported voltage: {voltage:F3} V";
            }
        }
        catch (Exception ex)
        {
            AppendVoltageCliLine($"READ ERROR | {ex.Message}");
            VoltageCliStatusLabel.Text = "Voltage read failed.";
        }
        finally { ReadVoltageOnceButton.IsEnabled = true; }
    }

    private async void OnCopyVoltageCliClicked(object sender, EventArgs e)
    {
        var text = _voltageCliLog.ToString();
        if (string.IsNullOrWhiteSpace(text))
        {
            await DisplayAlert("Nothing to copy", "Start the voltage monitor or read the voltage once first.", "OK");
            return;
        }
        await Clipboard.Default.SetTextAsync(text);
        VoltageCliStatusLabel.Text = "Voltage diagnostic log copied to clipboard.";
    }

    private void AppendVoltageCliLine(string line)
    {
        _voltageCliLog.AppendLine(line);
        const int maxCharacters = 12000;
        if (_voltageCliLog.Length > maxCharacters)
            _voltageCliLog.Remove(0, _voltageCliLog.Length - maxCharacters);
        MainThread.BeginInvokeOnMainThread(() =>
            VoltageCliOutputLabel.Text = "A-Rigator Voltage CLI\\n" + _voltageCliLog.ToString());
    }

    private void OnStopVoltageMonitorClicked(object sender, EventArgs e) => StopVoltageMonitor();

    private void StopVoltageMonitor() => _voltageMonitorCancellation?.Cancel();

    private async void OnBackToProfileClicked(object sender, EventArgs e)
    {
        await Shell.Current.GoToAsync("//main/profile");
    }

    private void OnDarkModeToggled(object? sender, ToggledEventArgs e)
    {
        Preferences.Default.Set("DarkModeEnabled", e.Value);
        if (Application.Current is not null)
        {
            Application.Current.UserAppTheme = e.Value ? AppTheme.Dark : AppTheme.Light;
        }
    }

    private async void OnFactoryResetClicked(object sender, EventArgs e)
    {
        var firstConfirmation = await DisplayAlert(
            "Factory reset robot and app?",
            "This will stop A-Rigator, erase its saved Wi-Fi network, operating mode and hardware calibration, then restart the robot. The app will also clear its saved robot pairing and return to the very first onboarding screen.",
            "Continue",
            "Cancel");
        if (!firstConfirmation) return;

        var finalConfirmation = await DisplayAlert(
            "This cannot be undone",
            "After A-Rigator accepts the reset command, it will restart and the current connection will be lost. The app will NOT wait for the robot to reconnect. You'll pair with it again from the beginning. Your sign-in account and cloud irrigation profiles will remain untouched.",
            "Reset robot and app",
            "Go back");
        if (!finalConfirmation) return;

        FactoryResetButton.IsEnabled = false;
        FactoryResetButton.Text = "RESETTING ROBOT AND APP…";
        try
        {
            // Send the reset once over whichever transport is currently active.
            // Firmware acknowledges the command before rebooting; no reconnect
            // or post-reset status read should be attempted.
            await _robotCommunicationService.SendCommandAsync(RobotControlCommand.FactoryReset);

            if (Shell.Current is AppShell appShell)
                await appShell.ResumeFirstTimeSetupAfterFactoryResetAsync();

            await DisplayAlert(
                "Factory reset started",
                "A-Rigator is restarting and the app has returned to first-time onboarding. Once the robot has restarted, discover and pair with it to begin setup again. Your account and cloud irrigation profiles are still available.",
                "OK");
        }
        catch (Exception ex)
        {
            await DisplayAlert(
                "Factory reset could not be confirmed",
                $"The app did not receive confirmation that A-Rigator accepted the reset command. Check the robot's current state before trying again.\n\n{ex.Message}",
                "OK");
        }
        finally
        {
            FactoryResetButton.IsEnabled = true;
            FactoryResetButton.Text = "FACTORY RESET ROBOT AND APP";
        }
    }

    private async void OnUpdateWifiClicked(object sender, EventArgs e)
    {
        var confirmed = await DisplayAlert(
            "Update A-Rigator's Wi-Fi?",
            "A-Rigator will erase its currently saved router network. In Local Mode, Bluetooth stays connected. In Remote Mode, the robot first returns to Local Bluetooth mode. You'll then choose a new Wi-Fi network and enter its password.",
            "Continue",
            "Cancel");
        if (!confirmed) return;

        var wasRemote = _robotCommunicationService.PreferredConnectionMode == RobotConnectionMode.IoT;
        var oldWifiCleared = false;
        UpdateWifiButtonBusy(true);
        WifiTransitionOverlay.IsVisible = true;

        try
        {
            if (wasRemote)
            {
                WifiTransitionTitleLabel.Text = "Returning to Local Mode";
                WifiTransitionMessageLabel.Text =
                    "Please wait while A-Rigator safely switches from remote control to Bluetooth. Keep the robot powered on and nearby.";

                // This sends SwitchLocal over MQTT and lets the firmware shut
                // down Wi-Fi/MQTT before it starts BLE advertising again.
                await _robotCommunicationService.SwitchConnectionModeAsync(RobotConnectionMode.BLE);

                WifiTransitionTitleLabel.Text = "Reconnecting over Bluetooth";
                WifiTransitionMessageLabel.Text =
                    "A-Rigator is restarting Bluetooth. Keep this screen open; the app is waiting for the robot to become discoverable.";

                await ConnectProvisioningWithRetryAsync(TimeSpan.FromSeconds(35));
            }
            else
            {
                // Local Mode already owns BLE. Do not disconnect the active
                // robot transport or trigger a needless radio handoff.
                WifiTransitionTitleLabel.Text = "Keeping Bluetooth connected";
                WifiTransitionMessageLabel.Text =
                    "A-Rigator is already in Local Mode. The app will keep Bluetooth active while it clears the saved router network.";

                await _robotProvisioningService.ConnectAsync();
            }

            WifiTransitionTitleLabel.Text = "Removing saved Wi-Fi";
            WifiTransitionMessageLabel.Text =
                "Clearing the old router credentials. Bluetooth remains available for the next setup step.";

            var result = await _robotProvisioningService.ForgetSavedWifiAsync();
            if (!result.Success)
                throw new InvalidOperationException(result.Message);
            oldWifiCleared = true;

            _robotCommunicationService.PreferredConnectionMode = RobotConnectionMode.BLE;

            WifiTransitionTitleLabel.Text = "Opening Wi-Fi discovery";
            WifiTransitionMessageLabel.Text =
                "The old network has been removed. You can now select the replacement Wi-Fi network.";

            if (Shell.Current is AppShell appShell)
                await appShell.BeginWifiReplacementFlowAsync();
            else
                throw new InvalidOperationException("The app could not open the Wi-Fi discovery screen.");
        }
        catch (Exception ex)
        {
            WifiTransitionOverlay.IsVisible = false;
            await DisplayAlert(
                "Couldn't start Wi-Fi setup",
                oldWifiCleared
                    ? $"The old Wi-Fi network was cleared, but the app could not finish opening network selection. Keep A-Rigator powered on and nearby, then reopen Update Wi-Fi Settings.\n\n{ex.Message}"
                    : $"A-Rigator's existing Wi-Fi settings have not been confirmed as cleared. Keep the robot powered on and nearby, then try again.\n\n{ex.Message}",
                "OK");
        }
        finally
        {
            WifiTransitionOverlay.IsVisible = false;
            UpdateWifiButtonBusy(false);
        }
    }

    private async Task ConnectProvisioningWithRetryAsync(TimeSpan timeout)
    {
        using var cancellation = new CancellationTokenSource(timeout);
        Exception? lastError = null;

        while (!cancellation.IsCancellationRequested)
        {
            try
            {
                await _robotProvisioningService.ConnectAsync(cancellation.Token);
                return;
            }
            catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
            {
                break;
            }
            catch (Exception ex)
            {
                lastError = ex;
                try
                {
                    await Task.Delay(TimeSpan.FromSeconds(1), cancellation.Token);
                }
                catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
                {
                    break;
                }
            }
        }

        throw new TimeoutException(
            "A-Rigator did not become available over Bluetooth before the wait period expired.",
            lastError);
    }

    private void UpdateWifiButtonBusy(bool isBusy)
    {
        var button = this.FindByName<Button>("UpdateWifiSettingsButton");
        if (button is not null)
        {
            button.IsEnabled = !isBusy;
            button.Text = isBusy ? "UPDATING WI-FI…" : "UPDATE WI-FI SETTINGS";
        }
    }

    private async void OnAccountClicked(object sender, EventArgs e)
    {
        await Shell.Current.GoToAsync("account");
    }


    private async void OnSettingsPageAppearing(object? sender, EventArgs e)
    {
        await RefreshInstalledFirmwareVersionAsync();
        await RefreshAudioVolumeAsync();
        await RefreshLedOutputAsync();
        await RefreshHardwareConfigurationAsync();
    }

    private void OnAudioVolumeChanged(object? sender, ValueChangedEventArgs e)
    {
        AudioVolumeValueLabel.Text = $"{(int)Math.Round(e.NewValue)} / 30";
    }

    private async Task RefreshAudioVolumeAsync()
    {
        try
        {
            var status = await _robotCommunicationService.GetStatusAsync();
            if (status?.AudioVolume is int volume && volume is >= 0 and <= 30)
            {
                AudioVolumeSlider.Value = volume;
                AudioVolumeStatusLabel.Text = $"Robot volume: {volume}/30";
            }
            else AudioVolumeStatusLabel.Text = "Update the firmware to read its saved volume.";
        }
        catch { AudioVolumeStatusLabel.Text = "Connect to A-Rigator to read its saved volume."; }
    }

    private async void OnApplyAudioVolumeClicked(object sender, EventArgs e)
    {
        var volume = (int)Math.Round(AudioVolumeSlider.Value);
        ApplyAudioVolumeButton.IsEnabled = false;
        ApplyAudioVolumeButton.Text = "SAVING…";
        try
        {
            await _robotCommunicationService.SetAudioVolumeAsync(volume);
            AudioVolumeStatusLabel.Text = $"Volume saved on A-Rigator: {volume}/30";
        }
        catch (Exception ex) { AudioVolumeStatusLabel.Text = $"Couldn't save volume: {ex.Message}"; }
        finally
        {
            ApplyAudioVolumeButton.IsEnabled = true;
            ApplyAudioVolumeButton.Text = "APPLY VOLUME";
        }
    }

    private async Task RefreshLedOutputAsync()
    {
        try
        {
            var status = await _robotCommunicationService.GetStatusAsync();
            LedOutputStatusLabel.Text = status?.LedOutputEnabled is bool enabled
                ? enabled ? "ON" : "OFF"
                : "Unavailable";
        }
        catch
        {
            LedOutputStatusLabel.Text = "Connect to robot";
        }
    }

    private async void OnLedOnClicked(object sender, EventArgs e) =>
        await SetLedOutputFromAppAsync(true);

    private async void OnLedOffClicked(object sender, EventArgs e) =>
        await SetLedOutputFromAppAsync(false);

    private async Task SetLedOutputFromAppAsync(bool enabled)
    {
        LedOnButton.IsEnabled = false;
        LedOffButton.IsEnabled = false;
        LedOutputStatusLabel.Text = enabled ? "Turning on…" : "Turning off…";
        try
        {
            await _robotCommunicationService.SetLedOutputAsync(enabled);
            LedOutputStatusLabel.Text = enabled ? "ON" : "OFF";
        }
        catch (Exception ex)
        {
            LedOutputStatusLabel.Text = $"Couldn't change LED: {ex.Message}";
        }
        finally
        {
            LedOnButton.IsEnabled = true;
            LedOffButton.IsEnabled = true;
        }
    }

    private async Task RefreshInstalledFirmwareVersionAsync()
    {
        InstalledFirmwareVersionLabel.Text = "Checking…";
        try
        {
            var status = await _robotCommunicationService.GetStatusAsync();
            InstalledFirmwareVersionLabel.Text = string.IsNullOrWhiteSpace(status?.FirmwareVersion)
                ? "Unavailable"
                : status.FirmwareVersion;
        }
        catch
        {
            InstalledFirmwareVersionLabel.Text = "Robot offline";
        }
    }

    private async void OnLoadHardwareConfigClicked(object sender, EventArgs e) =>
        await RefreshHardwareConfigurationAsync();

    private async Task RefreshHardwareConfigurationAsync()
    {
        HardwareConfigStatusLabel.Text = "Reading calibration from A-Rigator…";
        try
        {
            var status = await _robotCommunicationService.GetStatusAsync();
            if (status is null ||
                status.SteeringLeftAngle is null || status.SteeringCenterAngle is null || status.SteeringRightAngle is null ||
                status.NozzleMinimumAngle is null || status.NozzleCenterAngle is null || status.NozzleMaximumAngle is null ||
                status.NozzleLeftSectorMaximumAngle is null || status.NozzleRightSectorMinimumAngle is null)
                throw new InvalidOperationException("The connected firmware does not report hardware calibration. Update the ESP32 firmware first.");

            SteeringLeftEntry.Text = status.SteeringLeftAngle.Value.ToString();
            SteeringCenterEntry.Text = status.SteeringCenterAngle.Value.ToString();
            SteeringRightEntry.Text = status.SteeringRightAngle.Value.ToString();
            NozzleMinimumEntry.Text = status.NozzleMinimumAngle.Value.ToString();
            NozzleCenterEntry.Text = status.NozzleCenterAngle.Value.ToString();
            NozzleMaximumEntry.Text = status.NozzleMaximumAngle.Value.ToString();
            NozzleLeftSectorEntry.Text = status.NozzleLeftSectorMaximumAngle.Value.ToString();
            NozzleRightSectorEntry.Text = status.NozzleRightSectorMinimumAngle.Value.ToString();
            HardwareConfigStatusLabel.Text = "Loaded the robot's current saved calibration.";
        }
        catch (Exception ex)
        {
            HardwareConfigStatusLabel.Text = $"Couldn't load robot calibration: {ex.Message}";
        }
    }

    private async void OnSaveHardwareConfigClicked(object sender, EventArgs e)
    {
        if (!TryReadAngle(SteeringLeftEntry, out var steerLeft) ||
            !TryReadAngle(SteeringCenterEntry, out var steerCenter) ||
            !TryReadAngle(SteeringRightEntry, out var steerRight) ||
            !TryReadAngle(NozzleMinimumEntry, out var nozzleMin) ||
            !TryReadAngle(NozzleCenterEntry, out var nozzleCenter) ||
            !TryReadAngle(NozzleMaximumEntry, out var nozzleMax) ||
            !TryReadAngle(NozzleLeftSectorEntry, out var nozzleLeft) ||
            !TryReadAngle(NozzleRightSectorEntry, out var nozzleRight))
        {
            await DisplayAlert("Invalid calibration", "Enter whole-number servo angles from 0 to 180.", "OK");
            return;
        }

        var configuration = new RobotHardwareConfiguration
        {
            SteeringLeftAngle = steerLeft,
            SteeringCenterAngle = steerCenter,
            SteeringRightAngle = steerRight,
            NozzleMinimumAngle = nozzleMin,
            NozzleCenterAngle = nozzleCenter,
            NozzleMaximumAngle = nozzleMax,
            NozzleLeftSectorMaximumAngle = nozzleLeft,
            NozzleRightSectorMinimumAngle = nozzleRight
        };

        try
        {
            configuration.Validate();
            var confirmed = await DisplayAlert(
                "Apply robot calibration?",
                "The ESP32 will validate and save these values. Servo movement may be sharp; keep the wheels lifted, keep the pump off, and check linkage clearance before driving.",
                "Apply",
                "Cancel");
            if (!confirmed) return;

            SaveHardwareConfigButton.IsEnabled = false;
            SaveHardwareConfigButton.Text = "SAVING…";
            await _robotCommunicationService.ApplyHardwareConfigurationAsync(configuration);
            HardwareConfigStatusLabel.Text = "Robot acknowledged the calibration update. Reload to verify the saved values.";
        }
        catch (Exception ex)
        {
            HardwareConfigStatusLabel.Text = $"Calibration was not applied: {ex.Message}";
        }
        finally
        {
            SaveHardwareConfigButton.IsEnabled = true;
            SaveHardwareConfigButton.Text = "SAVE TO ROBOT";
        }
    }

    private static bool TryReadAngle(Entry entry, out int value) =>
        int.TryParse(entry.Text, out value) && value is >= 0 and <= 180;

    private async void OnCheckFirmwareSourceClicked(object sender, EventArgs e)
    {
        CheckFirmwareSourceButton.IsEnabled = false;
        ViewFirmwareCommitButton.IsVisible = false;
        FirmwareSourceActivity.IsVisible = true;
        FirmwareSourceActivity.IsRunning = true;
        FirmwareSourceStatusLabel.Text = "Checking GitHub…";
        FirmwareSourceDetailsLabel.Text = "Looking for changes to A-RigatorBot.ino.";

        try
        {
            var result = await _firmwareSourceUpdateService.CheckForUpdatesAsync();
            _firmwareCommitUrl = result.CommitUrl;

            if (result.IsFirstCheck)
            {
                FirmwareSourceStatusLabel.Text = "Source revision recorded";
                FirmwareSourceDetailsLabel.Text =
                    $"Baseline: {result.ShortSha}. Check again after a new firmware source commit is pushed.";
            }
            else if (result.HasChanged)
            {
                FirmwareSourceStatusLabel.Text = "Firmware source has changed";
                FirmwareSourceDetailsLabel.Text =
                    $"New source commit: {result.ShortSha}\n{result.CommitMessage}" +
                    (result.CommitDate is null ? string.Empty : $"\nUpdated {result.CommitDate.Value.ToLocalTime():g}");
            }
            else
            {
                FirmwareSourceStatusLabel.Text = "No new source changes";
                FirmwareSourceDetailsLabel.Text =
                    $"Latest checked revision: {result.ShortSha}" +
                    (result.CommitDate is null ? string.Empty : $" • {result.CommitDate.Value.ToLocalTime():g}");
            }

            ViewFirmwareCommitButton.IsVisible = !string.IsNullOrWhiteSpace(_firmwareCommitUrl);
        }
        catch (Exception ex)
        {
            FirmwareSourceStatusLabel.Text = "Unable to check for updates";
            FirmwareSourceDetailsLabel.Text = ex is HttpRequestException
                ? "Could not reach GitHub. Check your internet connection and try again."
                : $"GitHub check failed: {ex.Message}";
        }
        finally
        {
            FirmwareSourceActivity.IsRunning = false;
            FirmwareSourceActivity.IsVisible = false;
            CheckFirmwareSourceButton.IsEnabled = true;
        }
    }

    private async void OnViewFirmwareCommitClicked(object sender, EventArgs e)
    {
        if (Uri.TryCreate(_firmwareCommitUrl, UriKind.Absolute, out var uri))
            await Launcher.Default.OpenAsync(uri);
    }
}
