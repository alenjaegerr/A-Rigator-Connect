using System.Collections.ObjectModel;
using System.Text.Json;
using Microsoft.Maui.Storage;
using System.ComponentModel;
using System.Runtime.CompilerServices;
using System.Windows.Input;
using Microsoft.Maui.Networking;
using Microsoft.Maui.ApplicationModel;
using A_Rigator_Controller.Models;
using A_Rigator_Controller.Services;

namespace A_Rigator_Controller.ViewModels;

public sealed class DashboardViewModel : INotifyPropertyChanged
{
    private static readonly TimeSpan HeartbeatInterval = TimeSpan.FromMilliseconds(250);
    private static readonly TimeSpan StatusRefreshInterval = TimeSpan.FromSeconds(2);
    private readonly IRobotCommunicationService _communicationService;
    private readonly IUserProfileService _userProfileService;
    private readonly IWifiSettingsService _wifiSettingsService;
    private readonly IrrigationProfileService _irrigationProfileService;
    private readonly IRobotExperienceSettingsService _experienceSettingsService;
    private readonly IAccountService _accountService;
    private readonly IRobotAlertNotificationService _alertNotificationService;
    private bool _batteryCriticalAlertActive;
    private bool _obstacleAlertActive;
    private bool _waterLowAlertActive;
    private const float BatteryCriticalAlertVoltage = 4.90f;
    private const float BatteryCriticalAlertRecoveryVoltage = 5.10f;
    private const float WaterTankCapacityLiters = 7.5f;
    private const float WaterLowAlertPercent = 20.0f;
    private const float WaterLowAlertRecoveryPercent = 25.0f;
    private const string RobotAlertHistoryPreferenceKey = "arigator_robot_alert_history";
    private bool _loadingExperienceSettings;
    private int _selectedMusicTrackIndex;
    private int _activeMusicTrackIndex;
    private readonly SemaphoreSlim _partyCommandLock = new(1, 1);
    private string _selectedLedEffect = "Off";
    private CancellationTokenSource? _partySequenceCancellation;
    private bool _isPartySequenceRunning;
    private string _terrainBiasStatus = "Not active";
    private double _audioVolume = 25;
    private bool _audioVolumeDirty;
    private bool _isSavingAudioVolume;
    private static readonly IReadOnlyList<string> MusicTrackOptions = new[] { "No Music", "24K Magic — Bruno Mars · 0024.mp3", "Waltz No. 2 — Dmitri Shostakovich · 0025.mp3", "Waltz of the Flowers — Tchaikovsky · 0026.mp3", "Baby Shark Dance — PINKFONG · 0027.mp3", "Raining in Manila — Lola Amour · 0028.mp3", "Magtanim Ay Di Biro — Filipino Folk Song · 0029.mp3", "Basang-Basa Sa Ulan — Aegis · 0030.mp3", "Zen Garden Ambience — 30 Minutes · 0031.mp3", "Nighttime in a Philippine Rural Town · 0032.mp3", "It Will Rain — Bruno Mars · 0033.mp3" };
    private static readonly IReadOnlyList<string> LedEffectOptions = new[] { "Off", "Solid", "Pulse", "Flash" };
    private readonly SemaphoreSlim _commandLock = new(1, 1);
    private readonly SemaphoreSlim _statusLock = new(1, 1);
    private CancellationTokenSource? _monitoringCancellation;
    private Task? _monitoringTask;
    private RobotStatus? _latestStatus;
    private RobotControlCommand? _activeMotorCommand;
    private bool _pumpRequested;
    private string _message = string.Empty;
    private int _reconnectTicks;
    private bool _hasAttemptedConnection;
    private bool _hasEverConnected;
    private bool _isRefreshing;
    private bool _isCommandRunning;
    private bool _isManualTerrainModeActive;
    private bool _isNozzleSweepActive;
    private RobotConnectionMode? _pendingConnectionMode;
    private bool _isModeTransitioning;
    private bool _isModeSwitchFailed;
    private RobotConnectionMode _previousConnectionMode = RobotConnectionMode.BLE;

    public DashboardViewModel(
        IRobotCommunicationService communicationService,
        IUserProfileService userProfileService,
        IWifiSettingsService wifiSettingsService,
        IrrigationProfileService irrigationProfileService,
        IRobotExperienceSettingsService experienceSettingsService,
        IAccountService accountService,
        IRobotAlertNotificationService alertNotificationService)
    {
        _communicationService = communicationService;
        _userProfileService = userProfileService;
        _wifiSettingsService = wifiSettingsService;
        _irrigationProfileService = irrigationProfileService;
        _experienceSettingsService = experienceSettingsService;
        _accountService = accountService;
        _alertNotificationService = alertNotificationService;
        LoadRobotAlerts();
        var savedExperienceSettings = _experienceSettingsService.LoadLocal();
        _selectedMusicTrackIndex = Math.Clamp(savedExperienceSettings.MusicTrack, 0, 10);
        _selectedLedEffect = RobotExperienceSettings.NormalizeLedEffect(savedExperienceSettings.LedEffect);
        _irrigationProfileService.SelectedProfileChanged += OnSelectedIrrigationProfileChanged;
        _communicationService.ConnectionStateChanged += OnConnectionStateChanged;
        _communicationService.RemoteHealthChanged += OnRemoteHealthChanged;
        Connectivity.ConnectivityChanged += OnConnectivityChanged;

        ForwardCommand = new Command(async () => await SetMotorCommandAsync(RobotControlCommand.Forward), () => CanManualControl);
        ReverseCommand = new Command(async () => await SetMotorCommandAsync(RobotControlCommand.Reverse), () => CanManualControl);
        SteerLeftCommand = new Command(async () => await SetSteeringAsync(RobotControlCommand.SteerLeft), () => CanManualControl);
        SteerRightCommand = new Command(async () => await SetSteeringAsync(RobotControlCommand.SteerRight), () => CanManualControl);
        SteerCenterCommand = new Command(async () => await SetSteeringAsync(RobotControlCommand.SteerCenter), () => CanManualControl);
        StartManualTerrainCommand = new Command(async () => await SetManualTerrainModeAsync(true), () => CanManualControl && !IsManualTerrainModeActive);
        StopManualTerrainCommand = new Command(async () => await SetManualTerrainModeAsync(false), () => CanControl && IsManualTerrainModeActive);
        NozzleSweepLeftCommand = new Command(async () => await SweepNozzleAsync(RobotControlCommand.NozzleSweepLeft, "Left sweep"), () => CanManualControl || CanTerrainIrrigationControl);
        NozzleSweepBackCommand = new Command(async () => await SweepNozzleAsync(RobotControlCommand.NozzleSweepBack, "Back sweep"), () => CanManualControl || CanTerrainIrrigationControl);
        NozzleSweepRightCommand = new Command(async () => await SweepNozzleAsync(RobotControlCommand.NozzleSweepRight, "Right sweep"), () => CanManualControl || CanTerrainIrrigationControl);
        NozzleSweepFullCommand = new Command(async () => await SweepNozzleAsync(RobotControlCommand.NozzleSweepFull, "Full sweep"), () => CanManualControl || CanTerrainIrrigationControl);
        NozzleSweepStopCommand = new Command(async () => await StopNozzleSweepAsync(), () => CanManualControl || CanTerrainIrrigationControl);
        StopCommand = new Command(async () => await StopAsync(), () => CanControl);
        PumpOnCommand = new Command(async () => await SetPumpAsync(true), () => CanManualControl || CanTerrainIrrigationControl);
        PumpOffCommand = new Command(async () => await SetPumpAsync(false), () => CanControl);
        ResetShieldCommand = new Command(async () => await ResetShieldAsync(), () => CanControl);
        RefreshCommand = new Command(async () => await RefreshStatusAsync(), () => IsConnected);
        StartAutonomousCommand = new Command(async () => await StartAutonomousAsync(), () => CanStartAutonomous);
        StopAutonomousCommand = new Command(async () => await StopAutonomousAsync(), () => CanStopAutonomous);
        StartPathwayCommand = new Command(async () => await StartPathwayAsync(), () => CanStartAutonomous);
        StopPathwayCommand = new Command(async () => await StopPathwayAsync(), () => CanStopPathway);
        StartTerrainCommand = new Command(async () => await StartTerrainAsync(), () => CanStartAutonomous);
        TerrainBiasLeftCommand = new Command(async () => await SetTerrainBiasAsync(RobotControlCommand.TerrainBiasLeft), () => CanAdjustTerrainBias);
        TerrainBiasRightCommand = new Command(async () => await SetTerrainBiasAsync(RobotControlCommand.TerrainBiasRight), () => CanAdjustTerrainBias);
        TerrainBiasCenterCommand = new Command(async () => await SetTerrainBiasAsync(RobotControlCommand.TerrainBiasCenter), () => CanAdjustTerrainBias);
        StopTerrainCommand = new Command(async () => await StopTerrainAsync(), () => CanStopTerrain);
        PlayPartyTrackCommand = new Command(async () => await PlaySelectedPartyTrackAsync(), () => CanPlaySelectedPartyTrack);
        StartRandomPartyCommand = new Command(async () => await StartRandomPartySequenceAsync(), () => CanStartPartyMode);
        StopPartyCommand = new Command(async () => await StopPartyModeAsync(), () => CanControl);
        ApplyAudioVolumeCommand = new Command(async () => await ApplyAudioVolumeAsync(), () => CanApplyAudioVolume);
        LoadAudioVolumeCommand = new Command(async () => await LoadAudioVolumeAsync(), () => CanControl);
        RetryConnectionCommand = new Command(() => ReconnectRequested?.Invoke(this, EventArgs.Empty), () => !IsConnected && !IsConnecting);
        SelectBleModeCommand = new Command(() => LocalModeSelectionRequested?.Invoke(this, EventArgs.Empty));
        SelectRemoteModeCommand = new Command(() => RemoteModeSelectionRequested?.Invoke(this, EventArgs.Empty));
        ChangeWifiNetworkCommand = new Command(() => RemoteWifiSetupRequested?.Invoke(this, EventArgs.Empty));
        RetryModeSwitchCommand = new Command(async () => await SelectConnectionModeAsync(_pendingConnectionMode ?? DisplayedConnectionMode));
        GoBackConnectionModeCommand = new Command(async () => await RestorePreviousConnectionModeAsync());
        ClearRobotAlertsCommand = new Command(ClearRobotAlerts);
    }

    public event PropertyChangedEventHandler? PropertyChanged;
    public event EventHandler? RemoteWifiSetupRequested;
    public event EventHandler? RemoteModeSelectionRequested;
    public event EventHandler? LocalModeSelectionRequested;
    public event EventHandler? ReconnectRequested;

    public ObservableCollection<IrrigationProfile> IrrigationProfiles => _irrigationProfileService.Profiles;

    public ObservableCollection<RobotAlert> RobotAlerts { get; } = new();

    public bool HasRobotAlerts => RobotAlerts.Count > 0;

    public bool HasNoRobotAlerts => RobotAlerts.Count == 0;

    public ICommand ClearRobotAlertsCommand { get; }

    public IrrigationProfile? SelectedIrrigationProfile
    {
        get => _irrigationProfileService.SelectedProfile;
        set
        {
            if (value is null || value.Id == _irrigationProfileService.SelectedProfile?.Id) return;
            _irrigationProfileService.SelectProfile(value.Id);
        }
    }

    public string SelectedIrrigationProfileSummary => _irrigationProfileService.SelectedProfile is { } profile
        ? $"{profile.Name} · L {profile.LeftDurationSeconds}s / B {profile.BackDurationSeconds}s / R {profile.RightDurationSeconds}s · {profile.RepeatCount} pass(es)"
        : "No irrigation profile selected";

    public string SelectedIrrigationProfileSequenceSummary
    {
        get
        {
            var profile = _irrigationProfileService.SelectedProfile;
            if (profile is null) return "Create or select an irrigation profile before starting Pathway Mode.";

            var phases = new List<string>();
            if (profile.LeftDurationSeconds > 0) phases.Add($"Left {profile.LeftDurationSeconds}s");
            if (profile.BackDurationSeconds > 0) phases.Add($"Back {profile.BackDurationSeconds}s");
            if (profile.RightDurationSeconds > 0) phases.Add($"Right {profile.RightDurationSeconds}s");

            return phases.Count == 0
                ? "The selected profile has no active watering direction."
                : $"At each irrigation marker: {string.Join(" → ", phases)} · {profile.RepeatCount} pass(es)";
        }
    }

    public string RobotName => "A-Rigator";

    public string Greeting
    {
        get
        {
            // A fresh install has no saved display name. Treat that as an
            // expected onboarding state instead of allowing a null binding value
            // to crash MainPage while MAUI evaluates the Greeting binding.
            var displayName = _userProfileService.GetDisplayName();
            var firstName = displayName?
                .Split(' ', StringSplitOptions.RemoveEmptyEntries)
                .FirstOrDefault();

            return string.IsNullOrWhiteSpace(firstName)
                ? "Hello there!"
                : $"Hello, {firstName}!";
        }
    }

    public string MascotImage
    {
        get
        {
            if (BatteryPercentage is int battery && battery <= 15) return "mascot_low_battery.png";
            if (IsAutonomous) return "mascot_working.png";
            if (RobotStatus == "IDLE") return "mascot_sleeping.png";
            if (!IsConnected) return "mascot_curious.png";
            return "mascot_happy.png";
        }
    }

    public string ConnectionStatus => IsModeSwitchFailed
        ? "Not confirmed"
        : _communicationService.ConnectionState switch
    {
        ConnectionState.Connected => "Connected",
        ConnectionState.Connecting => "Connecting",
        ConnectionState.Reconnecting => "Reconnecting",
        _ => "Not connected"
    };

    public string RobotStatus => _latestStatus?.State.ToString().ToUpperInvariant() ?? "UNAVAILABLE";

    public string ModeStatus => IsAutonomous
        ? _latestStatus?.AutonomousMode switch
        {
            "TERRAIN" => "TERRAIN MODE",
            "PATHWAY" => "PATHWAY MODE",
            "GENERIC" => "AUTONOMOUS",
            _ => "AUTONOMOUS"
        }
        : _latestStatus?.Mode?.ToString().ToUpperInvariant() ?? "UNAVAILABLE";

    public string PumpStatus => _latestStatus is null
        ? "UNAVAILABLE"
        : _latestStatus.PumpIsOn ? "ON" : "OFF";

    public string MotorStatus => _activeMotorCommand?.ToString().ToUpperInvariant() ?? "STOPPED";

    private bool IsWaterTankEmpty =>
        _latestStatus?.WaterSensorValid == true &&
        ((_latestStatus.WaterDistanceCm is float distance && distance >= 13.0f) ||
         (_latestStatus.WaterLevelPercent is float percentage && percentage <= 0.0f));

    public string WaterStatus => _latestStatus?.WaterSensorValid != true
        ? "UNAVAILABLE"
        : IsWaterTankEmpty
            ? "EMPTY"
            : _latestStatus.WaterLevelPercent is float percentage
                ? $"{Math.Clamp((int)Math.Round(percentage), 0, 100)}%"
                : "UNAVAILABLE";

    public double WaterProgress => _latestStatus?.WaterSensorValid == true &&
        _latestStatus.WaterLevelPercent is float percentage
            ? Math.Clamp(percentage / 100.0, 0.0, 1.0)
            : 0.0;

    public string WaterRemainingLitersStatus =>
        _latestStatus?.WaterSensorValid == true &&
        _latestStatus.WaterLevelPercent is float percentage
            ? $"{(Math.Clamp(percentage, 0.0f, 100.0f) / 100.0f * WaterTankCapacityLiters):0.0} L estimated"
            : "UNAVAILABLE";

    public string WaterDistanceStatus => _latestStatus?.WaterSensorValid != true
        ? "Waiting for a valid water-level reading"
        : IsWaterTankEmpty
            ? _latestStatus.WaterDistanceCm is float distance
                ? $"Tank empty · {distance:0.0} cm detected"
                : "Tank is empty"
            : _latestStatus.WaterDistanceCm is float surfaceDistance
                ? $"Surface distance: {surfaceDistance:0.0} cm"
                : "Water level reading received";

    public string WaterSensorStatus => _latestStatus?.WaterSensorValid != true
        ? "SENSOR UNAVAILABLE"
        : IsWaterTankEmpty
            ? "TANK EMPTY"
            : "LIVE SENSOR";

    // Initial voltage-to-charge calibration supplied from the current battery observations.
    private const float BatteryCriticalVoltage = 4.90f;
    private const float BatteryHalfVoltage = 5.40f;
    private const float BatteryFullVoltage = 5.97f;
    private const double BatteryDisplaySmoothingFactor = 0.25;
    private double? _smoothedBatteryPercentage;

    public bool HasBatteryReading => _latestStatus?.BatteryVoltageValid == true && _latestStatus.BatteryVoltage is > 0;
    public string BatteryVoltageStatus => HasBatteryReading ? $"{_latestStatus!.BatteryVoltage!.Value:0.00} V" : "Waiting for sensor";
    private int? RawBatteryPercentage
    {
        get
        {
            if (!HasBatteryReading) return null;
            var voltage = _latestStatus!.BatteryVoltage!.Value;
            double percentage;
            if (voltage >= BatteryHalfVoltage)
            {
                percentage = 50.0 + ((voltage - BatteryHalfVoltage) /
                    (BatteryFullVoltage - BatteryHalfVoltage) * 50.0);
            }
            else
            {
                percentage = 5.0 + ((voltage - BatteryCriticalVoltage) /
                    (BatteryHalfVoltage - BatteryCriticalVoltage) * 45.0);
            }
            return Math.Clamp((int)Math.Round(percentage), 0, 100);
        }
    }

    public int? BatteryPercentage => _smoothedBatteryPercentage is double value
        ? Math.Clamp((int)Math.Round(value), 0, 100)
        : RawBatteryPercentage;
    public double BatteryProgress => (BatteryPercentage ?? 0) / 100.0;
    public string BatteryStatus => BatteryPercentage is int percentage ? $"{percentage}%" : "UNAVAILABLE";
    public string BatteryIndicatorIcon => BatteryPercentage is int percentage && percentage <= 15 ? "🪫" : "🔋";
    public string BatteryHealthLabel => !HasBatteryReading ? "NO READING" : BatteryPercentage is int percentage && percentage <= 15 ? "LOW BATTERY" : BatteryPercentage is int reserve && reserve <= 35 ? "BATTERY RESERVE" : "POWER GOOD";
    public string BatteryEstimateNote => HasBatteryReading ? "Estimated from voltage · verify against your battery specification" : "Waiting for a valid voltage reading from the robot";

    public string ObstacleDistanceStatus => _latestStatus is
        { ObstacleEchoDetected: true, ObstacleDistanceCm: float distance }
            ? $"{distance:0.0} cm"
            : _latestStatus?.ObstacleEchoDetected == false ? "No echo" : "UNAVAILABLE";

    public string ObstacleStopThresholdStatus => _latestStatus?.ObstacleStopThresholdCm is int threshold
        ? $"{threshold} cm"
        : "UNAVAILABLE";

    public string ManualControlTimeoutStatus => _latestStatus?.ManualControlTimeoutMs is uint timeout
        ? $"{timeout} ms"
        : "UNAVAILABLE";

    public string ObstacleStatus => _latestStatus is null
        ? "UNAVAILABLE"
        : _latestStatus.ObstacleEchoDetected switch
        {
            false => "NO ECHO",
            true when _latestStatus.ObstacleDetected == true => "DETECTED",
            true => "CLEAR",
            _ => "UNAVAILABLE"
        };

    // TCRT5000 digital output: black = HIGH (1), white = LOW (0).
    // Display physical GPIO numbers until left/right sensor placement is verified.
    public string LineGpio14Status => _latestStatus?.LineGpio14 switch
    {
        true => "BLACK",
        false => "WHITE",
        _ => "UNAVAILABLE"
    };

    public string LineGpio27Status => _latestStatus?.LineGpio27 switch
    {
        true => "BLACK",
        false => "WHITE",
        _ => "UNAVAILABLE"
    };

    public RobotConnectionMode PreferredConnectionMode => _communicationService.PreferredConnectionMode;

    public bool IsModeTransitioning
    {
        get => _isModeTransitioning;
        private set => SetField(ref _isModeTransitioning, value);
    }

    public bool IsModeSwitchFailed
    {
        get => _isModeSwitchFailed;
        private set => SetField(ref _isModeSwitchFailed, value);
    }

    public string ModeSwitchFailureMessage => _pendingConnectionMode == RobotConnectionMode.BLE
        ? "It seems A-Rigator didn't receive the Local Mode request. Check that the robot is nearby and try again."
        : "It seems A-Rigator didn't receive the Remote Mode request. Check its Wi-Fi connection and try again.";

    public bool IsConnectionOverlayVisible => IsModeTransitioning || IsConnecting;

    public string ConnectionOverlayTitle => IsModeTransitioning
        ? _pendingConnectionMode == RobotConnectionMode.BLE ? "Switching to Local Mode" : "Switching to Remote Mode"
        : "Connecting to A-Rigator";

    public string ConnectionOverlayMessage => IsModeTransitioning
        ? _pendingConnectionMode == RobotConnectionMode.BLE
            ? "A-Rigator is changing to Bluetooth. Waiting for its Local Mode signal…"
            : "A-Rigator is connecting to Wi-Fi and Remote IoT. Waiting for confirmation…"
        : PreferredConnectionMode == RobotConnectionMode.BLE
            ? "Looking for your A-Rigator nearby…"
            : "Connecting through the configured Remote IoT service…";

    // The requested mode is shown immediately while the robot completes its handoff.
    // Once telemetry arrives, firmware-reported mode becomes authoritative again.
    // saved phone preference is only a fallback before the first robot update.
    private RobotConnectionMode DisplayedConnectionMode
    {
        get
        {
            if (_pendingConnectionMode is RobotConnectionMode pending)
                return pending;
            var reportedMode = _latestStatus?.ConnectionMode ?? RobotConnectionMode.Unknown;
            return reportedMode is RobotConnectionMode.BLE or RobotConnectionMode.IoT
                ? reportedMode
                : PreferredConnectionMode;
        }
    }

    public string ConnectionModeLabel => DisplayedConnectionMode == RobotConnectionMode.BLE
        ? "Local"
        : "Remote";

    public string ConnectionModeDescription => DisplayedConnectionMode == RobotConnectionMode.BLE
        ? "Control A-Rigator when you're nearby. No internet needed."
        : "Control A-Rigator over the internet, wherever you are.";

    public bool IsBleModeSelected => DisplayedConnectionMode == RobotConnectionMode.BLE;

    public bool IsRemoteModeSelected => DisplayedConnectionMode == RobotConnectionMode.IoT;

    public string LocalModeButtonText => IsBleModeSelected ? "Local · Selected" : "Local";

    public string RemoteModeButtonText => IsRemoteModeSelected ? "Remote · Selected" : "Remote";

    public string ConnectionDetails => IsModeSwitchFailed
        ? "Mode change not confirmed. Choose Try Again or Go Back."
        : !IsConnected
        ? "Waiting to connect to A-Rigator."
        : _latestStatus is null
            ? "A-Rigator is connected. Waiting for its latest update."
            : _latestStatus.ConnectionMode == RobotConnectionMode.BLE
                ? "Connected nearby. You're ready to control A-Rigator."
                : "Connected remotely. You're ready to control A-Rigator.";

    public bool IsDisconnectedNoticeVisible => _hasAttemptedConnection && !IsConnected && !IsConnecting;

    public bool IsRemoteDisconnected => DisplayedConnectionMode == RobotConnectionMode.IoT && IsDisconnectedNoticeVisible;

    public string ConnectionNoticeTitle => _hasEverConnected
        ? "A-Rigator connection lost"
        : "A-Rigator isn't connected yet";

    public string ConnectionRecoveryMessage => DisplayedConnectionMode switch
    {
        RobotConnectionMode.IoT => "A-Rigator can't be reached right now. If you're nearby, choose Local for direct Bluetooth control without internet. Remote reconnection will continue when available.",
        RobotConnectionMode.BLE => _hasEverConnected
            ? "A-Rigator may be too far away or switched off. Move closer and make sure it's turned on, then try again."
            : "Move closer to A-Rigator and make sure it's turned on. Then try connecting again.",
        _ => "Choose Local or Remote to connect to A-Rigator."
    };

    public bool IsRemoteHealthVisible => IsRemoteModeSelected && _hasAttemptedConnection;

    public string RemoteHealthTitle => !_communicationService.IsRemoteBrokerConnected
        ? "Remote service unavailable"
        : !_communicationService.IsRemoteRobotResponsive
            ? "Waiting for A-Rigator"
            : _latestStatus?.WifiConnected == false
                ? "Robot Wi-Fi disconnected"
                : _latestStatus?.WifiRssi is int rssi && rssi <= -75
                    ? "Weak Wi-Fi signal"
                    : "Remote connection healthy";

    public string RemoteHealthMessage => !_communicationService.IsRemoteBrokerConnected
        ? "The app can't reach the remote service. If you're near A-Rigator, choose Local for direct Bluetooth control without internet."
        : !_communicationService.IsRemoteRobotResponsive
            ? "The cloud connection is working, but A-Rigator hasn't sent an update. If you're nearby, choose Local to recover control over Bluetooth."
            : _latestStatus?.WifiConnected == false
                ? "A-Rigator isn't connected to its router Wi-Fi. Move closer and reconnect it to your network."
                : _latestStatus?.WifiRssi is int rssi && rssi <= -75
                    ? "A-Rigator is responding, but its Wi-Fi signal is weak. Choose Local for a steadier nearby Bluetooth connection."
                    : "A-Rigator is online and sending updates. Remote control is ready.";

    public string WifiSignalStatus => _latestStatus?.WifiConnected != true
        ? "Wi-Fi signal unavailable"
        : _latestStatus?.WifiRssi is int rssi
            ? $"Wi-Fi signal: {GetWifiSignalQuality(rssi)} ({rssi} dBm)"
            : "Wi-Fi signal strength unavailable";

    public string LastRemoteUpdateStatus => _communicationService.LastRemoteTelemetryAt is DateTimeOffset updatedAt
        ? (DateTimeOffset.UtcNow - updatedAt).TotalSeconds < 2
            ? "Last robot update: just now"
            : (DateTimeOffset.UtcNow - updatedAt).TotalMinutes >= 1
                ? $"Last robot update: {(int)(DateTimeOffset.UtcNow - updatedAt).TotalMinutes} min ago"
                : $"Last robot update: {(int)(DateTimeOffset.UtcNow - updatedAt).TotalSeconds} sec ago"
        : "No robot updates received yet";

    private static string GetWifiSignalQuality(int rssi) => rssi switch
    {
        >= -55 => "Excellent",
        >= -67 => "Good",
        >= -75 => "Fair",
        _ => "Weak"
    };

    public string Message
    {
        get => _message;
        private set => SetField(ref _message, value);
    }

    public bool IsConnected => !IsModeSwitchFailed && _communicationService.ConnectionState == ConnectionState.Connected;

    public bool IsConnecting => IsModeTransitioning || _communicationService.ConnectionState is ConnectionState.Connecting or ConnectionState.Reconnecting;

    public bool IsRefreshing
    {
        get => _isRefreshing;
        private set => SetField(ref _isRefreshing, value);
    }

    public bool IsCommandRunning
    {
        get => _isCommandRunning;
        private set => SetField(ref _isCommandRunning, value);
    }

    // Diagnostic override: app-side readiness telemetry must not hide Local Mode controls.
    // The ESP32 remains authoritative and enforces its own command safety interlocks.
    public bool CanControl => IsConnected;

    public bool IsAutonomous => _latestStatus?.Mode == OperatingMode.Automatic;

    public bool CanStartAutonomous => CanControl && !IsAutonomous;

    public bool CanStopAutonomous => CanControl && IsAutonomous;

    public bool IsTerrainModeActive => string.Equals(_latestStatus?.AutonomousMode, "TERRAIN", StringComparison.OrdinalIgnoreCase);

    public bool IsPathwayModeActive => string.Equals(_latestStatus?.AutonomousMode, "PATHWAY", StringComparison.OrdinalIgnoreCase);

    public string TerrainBiasStatus
    {
        get => _terrainBiasStatus;
        private set
        {
            if (SetField(ref _terrainBiasStatus, value))
                OnPropertyChanged(nameof(TerrainBiasDisplayText));
        }
    }

    public string TerrainBiasDisplayText => $"Current requested bias: {TerrainBiasStatus}";

    public double AudioVolume
    {
        get => _audioVolume;
        set
        {
            if (SetField(ref _audioVolume, Math.Clamp(value, 0, 30)))
            {
                _audioVolumeDirty = true;
                OnPropertyChanged(nameof(AudioVolumeDisplay));
                OnPropertyChanged(nameof(CanApplyAudioVolume));
                (ApplyAudioVolumeCommand as Command)?.ChangeCanExecute();
            }
        }
    }

    public string AudioVolumeDisplay => $"{(int)Math.Round(AudioVolume)} / 30";
    public string AudioVolumeStatus { get; private set; } = "Connect to A-Rigator to load its saved volume.";
    public bool CanApplyAudioVolume => CanControl && !_isSavingAudioVolume;

    public bool CanPlaySelectedPartyTrack => CanStartPartyMode && SelectedMusicTrackIndex > 0;

    public bool CanStopPathway => CanControl && IsAutonomous && IsPathwayModeActive;

    public bool CanAdjustTerrainBias => CanControl && IsAutonomous && IsTerrainModeActive;

    public bool CanTerrainIrrigationControl => CanControl && IsAutonomous && IsTerrainModeActive;

    public bool CanStartPartyMode => CanControl && _latestStatus?.EmergencyStopLatched != true && _latestStatus?.PumpIsOn != true && !IsAutonomous && !_isManualTerrainModeActive && !_pumpRequested && _activeMotorCommand is null && !_isNozzleSweepActive && !_isPartySequenceRunning;

    public bool IsPartySequenceRunning => _isPartySequenceRunning;

    public IReadOnlyList<string> MusicTrackOptionsList => MusicTrackOptions;
    public IReadOnlyList<string> LedEffectOptionsList => LedEffectOptions;

    public int SelectedMusicTrackIndex
    {
        get => _selectedMusicTrackIndex;
        set
        {
            if (SetField(ref _selectedMusicTrackIndex, Math.Clamp(value, 0, 10)))
            {
                OnPropertyChanged(nameof(CanPlaySelectedPartyTrack));
                (PlayPartyTrackCommand as Command)?.ChangeCanExecute();
                if (!_loadingExperienceSettings) _ = SaveExperienceSettingsAsync();
            }
        }
    }

    public int ActiveMusicTrackIndex
    {
        get => _activeMusicTrackIndex;
        private set
        {
            if (SetField(ref _activeMusicTrackIndex, value))
                OnPropertyChanged(nameof(MusicPlaybackStatus));
        }
    }

    public string MusicPlaybackStatus => ActiveMusicTrackIndex > 0
        ? $"Robot confirmed: {MusicTrackOptions[ActiveMusicTrackIndex]}"
        : "No music confirmed as playing.";

    public string SelectedLedEffect
    {
        get => _selectedLedEffect;
        set
        {
            var normalized = RobotExperienceSettings.NormalizeLedEffect(value);
            if (SetField(ref _selectedLedEffect, normalized) && !_loadingExperienceSettings)
                _ = SaveExperienceSettingsAsync();
        }
    }

    public bool CanStopTerrain => CanControl && IsAutonomous && IsTerrainModeActive;

    public bool CanManualControl => CanControl && !IsAutonomous;

    public bool IsManualTerrainModeActive
    {
        get => _isManualTerrainModeActive;
        private set => SetField(ref _isManualTerrainModeActive, value);
    }

    public string ManualTerrainStatus => IsManualTerrainModeActive ? "ACTIVE" : "OFF";

    public bool IsControlWarningVisible => !IsConnected || _latestStatus?.EmergencyStopLatched == true;

    public string ControlAccessMessage => !IsConnected
        ? "Connect to A-Rigator through IoT or pair over Bluetooth for local control."
        : _latestStatus?.EmergencyStopLatched == true
            ? "Emergency stop is active. Reset it on the robot before operating."
            : string.Empty;

    public ICommand ForwardCommand { get; }

    public ICommand ReverseCommand { get; }

    public ICommand SteerLeftCommand { get; }

    public ICommand SteerRightCommand { get; }

    public ICommand SteerCenterCommand { get; }

    public ICommand StartManualTerrainCommand { get; }

    public ICommand StopManualTerrainCommand { get; }

    public ICommand NozzleSweepLeftCommand { get; }
    public ICommand NozzleSweepBackCommand { get; }
    public ICommand NozzleSweepRightCommand { get; }
    public ICommand NozzleSweepFullCommand { get; }
    public ICommand NozzleSweepStopCommand { get; }

    public ICommand StopCommand { get; }

    public ICommand PumpOnCommand { get; }

    public ICommand PumpOffCommand { get; }

    public ICommand ResetShieldCommand { get; }

    public ICommand RefreshCommand { get; }

    public ICommand StartAutonomousCommand { get; }

    public ICommand StopAutonomousCommand { get; }

    public ICommand StartPathwayCommand { get; }

    public ICommand StopPathwayCommand { get; }

    public ICommand StartTerrainCommand { get; }
    public ICommand TerrainBiasLeftCommand { get; }
    public ICommand TerrainBiasRightCommand { get; }
    public ICommand TerrainBiasCenterCommand { get; }
    public ICommand StopTerrainCommand { get; }

    public ICommand PlayPartyTrackCommand { get; }
    public ICommand StartRandomPartyCommand { get; }
    public ICommand StopPartyCommand { get; }
    public ICommand ApplyAudioVolumeCommand { get; }
    public ICommand LoadAudioVolumeCommand { get; }

    public ICommand RetryConnectionCommand { get; }

    public ICommand SelectBleModeCommand { get; }

    public ICommand SelectRemoteModeCommand { get; }

    public ICommand ChangeWifiNetworkCommand { get; }

    public ICommand RetryModeSwitchCommand { get; }

    public ICommand GoBackConnectionModeCommand { get; }

    public void StartMonitoring()
    {
        if (_monitoringCancellation is not null)
        {
            return;
        }

        _monitoringCancellation = new CancellationTokenSource();
        _ = LoadExperienceSettingsAsync();
        _monitoringTask = MonitorAsync(_monitoringCancellation.Token);
    }

    public void StopMonitoring()
    {
        var cancellation = _monitoringCancellation;
        if (cancellation is null)
        {
            return;
        }

        _monitoringCancellation = null;
        var shouldStopManualOutputs = !IsAutonomous &&
            (_activeMotorCommand is not null || _pumpRequested ||
             _isManualTerrainModeActive || _isNozzleSweepActive);
        cancellation.Cancel();
        _activeMotorCommand = null;
        _pumpRequested = false;
        NotifyControlStateChanged();
        _ = StopOutputsAfterMonitoringAsync(cancellation, shouldStopManualOutputs);
    }

    private async Task LoadAudioVolumeAsync()
    {
        if (!CanControl) return;
        try
        {
            var status = await _communicationService.GetStatusAsync();
            if (status?.AudioVolume is int volume && volume is >= 0 and <= 30)
            {
                _audioVolume = volume;
                _audioVolumeDirty = false;
                OnPropertyChanged(nameof(AudioVolume));
                OnPropertyChanged(nameof(AudioVolumeDisplay));
                AudioVolumeStatus = $"Robot volume: {volume}/30";
            }
            else
            {
                AudioVolumeStatus = "Robot did not report its saved volume. Check the firmware version.";
            }
        }
        catch (Exception ex)
        {
            AudioVolumeStatus = $"Couldn't read robot volume: {ex.Message}";
        }
        OnPropertyChanged(nameof(AudioVolumeStatus));
    }

    private async Task ApplyAudioVolumeAsync()
    {
        if (!CanApplyAudioVolume) return;
        _isSavingAudioVolume = true;
        OnPropertyChanged(nameof(CanApplyAudioVolume));
        (ApplyAudioVolumeCommand as Command)?.ChangeCanExecute();
        var volume = (int)Math.Round(AudioVolume);
        try
        {
            await _communicationService.SetAudioVolumeAsync(volume);
            _audioVolumeDirty = false;
            AudioVolumeStatus = $"Volume saved on A-Rigator: {volume}/30";
        }
        catch (Exception ex)
        {
            AudioVolumeStatus = $"Couldn't save volume: {ex.Message}";
        }
        finally
        {
            _isSavingAudioVolume = false;
            OnPropertyChanged(nameof(AudioVolumeStatus));
            OnPropertyChanged(nameof(CanApplyAudioVolume));
            (ApplyAudioVolumeCommand as Command)?.ChangeCanExecute();
        }
    }

    private async Task StartAutonomousAsync()
    {
        if (!CanStartAutonomous)
        {
            Message = "Connect to A-Rigator before starting autonomous irrigation.";
            return;
        }

        _activeMotorCommand = null;
        _pumpRequested = false;
        Message = "Applying the selected irrigation profile...";
        NotifyControlStateChanged();

        if (!await TryApplySelectedIrrigationProfileAsync())
            return;

        Message = "Sending autonomous start command to A-Rigator...";
        if (await SendCommandAsync(RobotControlCommand.AutonomousStart, CancellationToken.None))
            IsManualTerrainModeActive = false;
        await RefreshStatusAsync();

        if (IsAutonomous)
        {
            await ApplyExperienceSettingsToRobotAsync();
            Message = "Autonomous irrigation started. A-Rigator is now controlling its own movement and watering.";
        }
    }

    private async Task StopAutonomousAsync()
    {
        if (!CanStopAutonomous)
        {
            return;
        }

        Message = "Stopping autonomous irrigation...";
        NotifyControlStateChanged();

        await SendCommandAsync(RobotControlCommand.AutonomousStop, CancellationToken.None);
        await StopExperienceOutputsAsync();
        await RefreshStatusAsync();

        if (!IsAutonomous)
        {
            Message = "Autonomous irrigation stopped. Robot outputs are disabled.";
        }
    }

    private async Task StartPathwayAsync()
    {
        if (!CanStartAutonomous)
        {
            Message = "Connect to A-Rigator before starting Pathway Mode.";
            return;
        }

        _activeMotorCommand = null;
        _pumpRequested = false;
        Message = "Applying the selected irrigation profile...";
        NotifyControlStateChanged();
        if (!await TryApplySelectedIrrigationProfileAsync())
            return;

        Message = "Starting Pathway Mode: line-following operation...";
        if (await SendCommandAsync(RobotControlCommand.PathwayStart, CancellationToken.None))
            IsManualTerrainModeActive = false;
        await RefreshStatusAsync();
        if (IsAutonomous) await ApplyExperienceSettingsToRobotAsync();
    }

    private async Task StopPathwayAsync()
    {
        if (!CanStopPathway) return;
        Message = "Stopping Pathway Mode...";
        if (await SendCommandAsync(RobotControlCommand.PathwayStop, CancellationToken.None))
            await StopExperienceOutputsAsync();
        await RefreshStatusAsync();
    }

    private async Task StartTerrainAsync()
    {
        if (!CanStartAutonomous)
        {
            Message = "Connect to A-Rigator before starting Terrain Mode.";
            return;
        }

        _activeMotorCommand = null;
        _pumpRequested = false;
        Message = "Starting Terrain Mode. A-Rigator will move forward while the steering servo oscillates.";
        NotifyControlStateChanged();
        if (await SendCommandAsync(RobotControlCommand.TerrainStart, CancellationToken.None))
        {
            IsManualTerrainModeActive = false;
            TerrainBiasStatus = "Neutral";
        }
        await RefreshStatusAsync();
        if (IsAutonomous) await ApplyExperienceSettingsToRobotAsync();
        NotifyControlStateChanged();
    }

    private async Task SetTerrainBiasAsync(RobotControlCommand command)
    {
        if (!CanAdjustTerrainBias) return;
        var direction = command switch
        {
            RobotControlCommand.TerrainBiasLeft => "left",
            RobotControlCommand.TerrainBiasRight => "right",
            _ => "neutral"
        };
        if (await SendCommandAsync(command, CancellationToken.None))
        {
            TerrainBiasStatus = direction switch
            {
                "left" => "Left bias",
                "right" => "Right bias",
                _ => "Neutral"
            };
            Message = $"Terrain steering bias set to {direction}. Twist movement continues.";
        }
    }

    private async Task StopTerrainAsync()
    {
        if (!CanStopTerrain) return;
        Message = "Stopping Terrain Mode...";
        if (await SendCommandAsync(RobotControlCommand.TerrainStop, CancellationToken.None))
        {
            TerrainBiasStatus = "Not active";
            await StopExperienceOutputsAsync();
        }
        await RefreshStatusAsync();
        NotifyControlStateChanged();
    }

    private async Task SetMotorCommandAsync(RobotControlCommand command)
    {
        if (!CanManualControl)
        {
            Message = "Drive controls are available only while connected in Manual mode.";
            return;
        }

        _activeMotorCommand = command;
        Message = command == RobotControlCommand.Forward
            ? "Forward command active. Press STOP to halt."
            : "Reverse command active. Press STOP to halt.";
        NotifyControlStateChanged();
        await SendCommandAsync(command, CancellationToken.None);
    }

    private async Task SetManualTerrainModeAsync(bool enable)
    {
        if (enable && !CanManualControl) return;
        if (!enable && !CanControl) return;

        var command = enable ? RobotControlCommand.ManualTerrainStart : RobotControlCommand.ManualTerrainStop;
        Message = enable
            ? "Manual Terrain Mode enabled. Steering alternates between calibrated left and right; drive remains manual."
            : "Manual Terrain Mode disabled. Steering returned to center.";

        if (await SendCommandAsync(command, CancellationToken.None))
        {
            IsManualTerrainModeActive = enable;
            NotifyControlStateChanged();
        }
    }

    private async Task SetSteeringAsync(RobotControlCommand command)
    {
        if (!CanManualControl)
        {
            Message = "Steering is available only while connected in Manual mode.";
            return;
        }

        var direction = command switch
        {
            RobotControlCommand.SteerLeft => "maximum calibrated LEFT",
            RobotControlCommand.SteerRight => "maximum calibrated RIGHT",
            _ => "CENTER"
        };
        Message = $"Moving steering to {direction} position...";
        if (await SendCommandAsync(command, CancellationToken.None) && IsManualTerrainModeActive)
        {
            IsManualTerrainModeActive = false;
            NotifyControlStateChanged();
        }
    }

    private async Task SweepNozzleAsync(RobotControlCommand command, string sweepName)
    {
        if (!CanManualControl && !CanTerrainIrrigationControl)
        {
            Message = "Nozzle sweep is available in Manual Mode or active Terrain Mode.";
            return;
        }

        Message = $"{sweepName} started. It will continue until you stop it.";
        if (await SendCommandAsync(command, CancellationToken.None))
        {
            _isNozzleSweepActive = true;
            NotifyControlStateChanged();
        }
    }

    private async Task StopNozzleSweepAsync()
    {
        if (!CanManualControl && !CanTerrainIrrigationControl) return;
        Message = "Stopping nozzle sweep and centering the nozzle...";
        if (await SendCommandAsync(RobotControlCommand.NozzleSweepStop, CancellationToken.None))
        {
            _isNozzleSweepActive = false;
            NotifyControlStateChanged();
        }
    }

    private async Task SetPumpAsync(bool enable)
    {
        if (enable && !CanManualControl && !CanTerrainIrrigationControl)
        {
            Message = "Pump activation is available in Manual Mode or active Terrain Mode.";
            return;
        }

        _pumpRequested = enable;
        Message = enable ? "Pump command active. Press PUMP OFF to stop it." : "Pump off command sent.";
        NotifyControlStateChanged();
        await SendCommandAsync(enable ? RobotControlCommand.PumpOn : RobotControlCommand.PumpOff, CancellationToken.None);
    }

    private async Task StopAsync()
    {
        _activeMotorCommand = null;
        _pumpRequested = false;
        Message = "Stop requested. The robot will stop outputs if the selected control connection is lost.";
        NotifyControlStateChanged();
        if (await SendCommandAsync(RobotControlCommand.Stop, CancellationToken.None))
        {
            IsManualTerrainModeActive = false;
            _isNozzleSweepActive = false;
        }
        NotifyControlStateChanged();
    }

    private async Task ResetShieldAsync()
    {
        if (!CanControl)
        {
            Message = "Connect to A-Rigator before resetting the motor shield.";
            return;
        }

        _activeMotorCommand = null;
        _pumpRequested = false;
        Message = "Resetting motor shield...";
        NotifyControlStateChanged();
        await SendCommandAsync(RobotControlCommand.ResetShield, CancellationToken.None);
        if (string.IsNullOrEmpty(Message) || Message == "Resetting motor shield...")
        {
            Message = "Motor shield reset command sent.";
        }
    }

    private async Task MonitorAsync(CancellationToken cancellationToken)
    {
        var statusCounter = 0;
        var statusRefreshTicks = Math.Max(1, (int)(StatusRefreshInterval.TotalMilliseconds / HeartbeatInterval.TotalMilliseconds));
        using var timer = new PeriodicTimer(HeartbeatInterval);

        try
        {
            _hasAttemptedConnection = true;
            await RetryConnectionAsync(cancellationToken, quiet: true);

            while (await timer.WaitForNextTickAsync(cancellationToken))
            {
                if (IsModeTransitioning)
                    continue;

                if (!IsConnected)
                {
                    if (++_reconnectTicks >= 20)
                    {
                        _reconnectTicks = 0;
                        await RetryConnectionAsync(cancellationToken, quiet: true);
                    }
                    continue;
                }

                _reconnectTicks = 0;

                // Only Remote mode needs a phone-session heartbeat. BLE manual
                // actions are event-driven and the ESP32 detects BLE disconnects.
                var manualIntentActive = _activeMotorCommand is not null || _pumpRequested ||
                    IsManualTerrainModeActive || _isNozzleSweepActive;
                if (PreferredConnectionMode == RobotConnectionMode.IoT &&
                    manualIntentActive)
                {
                    await SendCommandAsync(RobotControlCommand.Heartbeat, cancellationToken);
                }

                if (++statusCounter >= statusRefreshTicks)
                {
                    statusCounter = 0;
                    await RefreshStatusAsync(cancellationToken);
                }
            }
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
        }
        catch (Exception)
        {
            Message = "Connection monitor recovered from an unexpected error. Automatic reconnection will continue.";
            NotifyConnectionStateChanged();
        }
    }

    private async Task RetryConnectionAsync(
        CancellationToken cancellationToken = default,
        bool quiet = false)
    {
        if (IsConnected)
        {
            await RefreshStatusAsync(cancellationToken);
            return;
        }

        _hasAttemptedConnection = true;
        if (!quiet)
            Message = PreferredConnectionMode == RobotConnectionMode.BLE
                ? "Searching for the paired A-Rigator over Bluetooth..."
                : "Connecting to A-Rigator through the configured Remote IoT service...";

        NotifyConnectionStateChanged();
        try
        {
            await _communicationService.ConnectAsync(cancellationToken);
            _hasEverConnected = true;
            OnPropertyChanged(nameof(ConnectionNoticeTitle));
            if (!quiet)
                Message = "A-Rigator connection restored.";
            await RefreshStatusAsync(cancellationToken);
            if (IsAutonomous)
                await ApplyExperienceSettingsToRobotAsync();
            else
                await TryApplySelectedIrrigationProfileAsync();
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
        }
        catch (Exception)
        {
            if (!quiet)
                Message = PreferredConnectionMode == RobotConnectionMode.BLE
                    ? "A-Rigator was not found over Bluetooth. Check that it is powered on and nearby."
                    : "A-Rigator is not reachable through Remote IoT. Check its router connection and cloud configuration.";
        }

        NotifyConnectionStateChanged();
    }

    private async Task SearchForRobotAsync()
    {
        await RetryConnectionAsync();
    }

    public async Task SelectConnectionModeAsync(RobotConnectionMode mode)
    {
        if (mode is not RobotConnectionMode.BLE and not RobotConnectionMode.IoT)
            return;
        if (IsModeTransitioning)
            return;

        var reportedMode = _latestStatus?.ConnectionMode ?? RobotConnectionMode.Unknown;
        if (PreferredConnectionMode == mode && reportedMode == mode && IsConnected)
            return;

        if (!IsModeSwitchFailed)
            _previousConnectionMode = DisplayedConnectionMode;
        _pendingConnectionMode = mode;
        IsModeSwitchFailed = false;
        _latestStatus = null;
        _smoothedBatteryPercentage = null;
        IsModeTransitioning = true;
        NotifyRobotTelemetryChanged();
        Message = mode == RobotConnectionMode.BLE
            ? "Switching to Local Mode. Waiting for A-Rigator to bring Bluetooth online..."
            : "Switching to Remote Mode. Waiting for A-Rigator to connect to Remote IoT...";
        NotifyConnectionStateChanged();

        _activeMotorCommand = null;
        _pumpRequested = false;
        _isNozzleSweepActive = false;
        IsManualTerrainModeActive = false;
        NotifyControlStateChanged();

        try
        {
            // Update the dashboard immediately. The communication manager sends
            // the request over the currently live transport, then releases it
            // after the firmware's acknowledgement grace period.
            await _communicationService.SwitchConnectionModeAsync(mode);

            // Do not call the transition complete merely because the request was
            // sent. Wait until destination transport telemetry confirms the mode.
            var deadline = DateTimeOffset.UtcNow.AddSeconds(30);
            Exception? lastError = null;
            while (DateTimeOffset.UtcNow < deadline)
            {
                try
                {
                    await _communicationService.ConnectAsync(CancellationToken.None);
                    var status = await _communicationService.GetStatusAsync(CancellationToken.None);
                    if (status?.ConnectionMode == mode)
                    {
                        _latestStatus = status;
                        _pendingConnectionMode = null;
                        IsModeTransitioning = false;
                        Message = mode == RobotConnectionMode.BLE
                            ? "Local Mode confirmed. Bluetooth control is ready."
                            : "Remote Mode confirmed. Remote IoT is connected.";
                        OnPropertyChanged(nameof(RobotStatus));
                        OnPropertyChanged(nameof(ModeStatus));
                        OnPropertyChanged(nameof(MascotImage));
                        NotifyConnectionStateChanged();
                        NotifyControlStateChanged();
                        if (!IsAutonomous)
                            await TryApplySelectedIrrigationProfileAsync();
                        return;
                    }
                }
                catch (Exception ex)
                {
                    lastError = ex;
                }

                await Task.Delay(1000);
            }

            // Keep the requested mode selected so the dashboard never snaps
            // back to the old transport. Remove the blocking overlay and allow
            // the user to retry or choose the other mode.
            IsModeTransitioning = false;
            IsModeSwitchFailed = true;
            Message = ModeSwitchFailureMessage;
            if (lastError is not null)
                System.Diagnostics.Debug.WriteLine($"A-Rigator mode confirmation timed out: {lastError.Message}");
            NotifyConnectionStateChanged();
        }
        catch (Exception ex)
        {
            IsModeTransitioning = false;
            IsModeSwitchFailed = true;
            Message = ModeSwitchFailureMessage;
            System.Diagnostics.Debug.WriteLine($"A-Rigator mode request failed: {ex.Message}");
            NotifyConnectionStateChanged();
        }
    }

    private async Task RestorePreviousConnectionModeAsync()
    {
        var restoreMode = _previousConnectionMode;
        _pendingConnectionMode = null;
        IsModeSwitchFailed = false;
        IsModeTransitioning = true;
        _latestStatus = null;
        _smoothedBatteryPercentage = null;
        _communicationService.PreferredConnectionMode = restoreMode;
        NotifyRobotTelemetryChanged();
        NotifyConnectionStateChanged();

        try
        {
            await _communicationService.ConnectAsync(CancellationToken.None);
            var deadline = DateTimeOffset.UtcNow.AddSeconds(12);
            while (DateTimeOffset.UtcNow < deadline)
            {
                var status = await _communicationService.GetStatusAsync(CancellationToken.None);
                if (status?.ConnectionMode == restoreMode)
                {
                    _latestStatus = status;
                    IsModeTransitioning = false;
                    IsModeSwitchFailed = false;
                    Message = restoreMode == RobotConnectionMode.BLE
                        ? "Returned to Local Mode."
                        : "Returned to Remote Mode.";
                    NotifyRobotTelemetryChanged();
                    NotifyConnectionStateChanged();
                    return;
                }
                await Task.Delay(800);
            }
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"Could not restore previous connection mode: {ex.Message}");
        }

        IsModeTransitioning = false;
        IsModeSwitchFailed = true;
        _pendingConnectionMode = restoreMode;
        Message = "The previous mode could not reconnect. Try again when A-Rigator is available.";
        NotifyConnectionStateChanged();
    }

    private void NotifyRobotTelemetryChanged()
    {
        OnPropertyChanged(nameof(RobotStatus));
        OnPropertyChanged(nameof(ModeStatus));
        OnPropertyChanged(nameof(MascotImage));
        OnPropertyChanged(nameof(PumpStatus));
        OnPropertyChanged(nameof(HasBatteryReading));
        OnPropertyChanged(nameof(BatteryVoltageStatus));
        OnPropertyChanged(nameof(BatteryPercentage));
        OnPropertyChanged(nameof(BatteryProgress));
        OnPropertyChanged(nameof(BatteryStatus));
        OnPropertyChanged(nameof(BatteryIndicatorIcon));
        OnPropertyChanged(nameof(BatteryHealthLabel));
        OnPropertyChanged(nameof(BatteryEstimateNote));
        OnPropertyChanged(nameof(WaterStatus));
        OnPropertyChanged(nameof(WaterProgress));
        OnPropertyChanged(nameof(WaterRemainingLitersStatus));
        OnPropertyChanged(nameof(WaterDistanceStatus));
        OnPropertyChanged(nameof(WaterSensorStatus));
        OnPropertyChanged(nameof(ConnectionDetails));
        NotifyControlStateChanged();
    }

    private void OnSelectedIrrigationProfileChanged(object? sender, EventArgs e)
    {
        MainThread.BeginInvokeOnMainThread(() =>
        {
            OnPropertyChanged(nameof(SelectedIrrigationProfile));
            OnPropertyChanged(nameof(SelectedIrrigationProfileSummary));
            OnPropertyChanged(nameof(SelectedIrrigationProfileSequenceSummary));
            Message = "Profile selection saved for the next autonomous irrigation run.";
        });
    }

    private async Task<bool> TryApplySelectedIrrigationProfileAsync()
    {
        var profile = _irrigationProfileService.SelectedProfile;
        if (profile is null || !IsConnected || IsAutonomous)
            return profile is not null;

        try
        {
            await _communicationService.ApplyIrrigationProfileAsync(profile);
            Message = $"'{profile.Name}' applied to A-Rigator for its next irrigation sequence.";
            return true;
        }
        catch (Exception)
        {
            Message = "Profile saved on this device, but A-Rigator did not confirm it. Reconnect and try selecting the profile again.";
            return false;
        }
    }

    private void NotifyConnectionStateChanged()
    {
        OnPropertyChanged(nameof(ConnectionStatus));
        OnPropertyChanged(nameof(IsModeTransitioning));
        OnPropertyChanged(nameof(IsModeSwitchFailed));
        OnPropertyChanged(nameof(ModeSwitchFailureMessage));
        OnPropertyChanged(nameof(IsConnectionOverlayVisible));
        OnPropertyChanged(nameof(ConnectionOverlayTitle));
        OnPropertyChanged(nameof(ConnectionOverlayMessage));
        OnPropertyChanged(nameof(ConnectionModeLabel));
        OnPropertyChanged(nameof(ConnectionModeDescription));
        OnPropertyChanged(nameof(PreferredConnectionMode));
        OnPropertyChanged(nameof(IsBleModeSelected));
        OnPropertyChanged(nameof(IsRemoteModeSelected));
        OnPropertyChanged(nameof(LocalModeButtonText));
        OnPropertyChanged(nameof(RemoteModeButtonText));
        OnPropertyChanged(nameof(ConnectionDetails));
        OnPropertyChanged(nameof(IsDisconnectedNoticeVisible));
        OnPropertyChanged(nameof(IsRemoteDisconnected));
        OnPropertyChanged(nameof(IsRemoteHealthVisible));
        OnPropertyChanged(nameof(RemoteHealthTitle));
        OnPropertyChanged(nameof(RemoteHealthMessage));
        OnPropertyChanged(nameof(WifiSignalStatus));
        OnPropertyChanged(nameof(LastRemoteUpdateStatus));
        OnPropertyChanged(nameof(ConnectionNoticeTitle));
        OnPropertyChanged(nameof(ConnectionRecoveryMessage));
        OnPropertyChanged(nameof(IsConnected));
        OnPropertyChanged(nameof(IsConnecting));
        OnPropertyChanged(nameof(CanControl));
        OnPropertyChanged(nameof(IsControlWarningVisible));
        OnPropertyChanged(nameof(ControlAccessMessage));
        (RetryConnectionCommand as Command)?.ChangeCanExecute();
        (RetryModeSwitchCommand as Command)?.ChangeCanExecute();
        (GoBackConnectionModeCommand as Command)?.ChangeCanExecute();
        NotifyControlStateChanged();
    }

    private void ProcessRobotAlerts(RobotStatus? status)
    {
        if (status is null)
            return;

        if (status.BatteryVoltageValid && status.BatteryVoltage is float voltage)
        {
            if (voltage <= BatteryCriticalAlertVoltage)
            {
                if (!_batteryCriticalAlertActive)
                {
                    PublishRobotAlert(new RobotAlert
                    {
                        Category = "battery-critical",
                        Title = "A-Rigator battery critically low",
                        Message = $"Battery is at {voltage:0.00} V. Stop operation and recharge the robot."
                    });
                }
                _batteryCriticalAlertActive = true;
            }
            else if (voltage >= BatteryCriticalAlertRecoveryVoltage)
            {
                _batteryCriticalAlertActive = false;
            }
        }

        if (status.ObstacleDetected is bool obstacleDetected)
        {
            if (obstacleDetected && !_obstacleAlertActive)
            {
                var distanceText = status.ObstacleDistanceCm is float distance
                    ? $" Detected at approximately {distance:0.0} cm."
                    : string.Empty;
                PublishRobotAlert(new RobotAlert
                {
                    Category = "obstacle",
                    Title = "Obstacle detected",
                    Message = $"A-Rigator detected an obstacle ahead.{distanceText}"
                });
            }
            _obstacleAlertActive = obstacleDetected;
        }

        if (status.WaterSensorValid == true &&
            status.WaterLevelPercent is float waterPercent)
        {
            waterPercent = Math.Clamp(waterPercent, 0.0f, 100.0f);
            if (waterPercent <= WaterLowAlertPercent)
            {
                if (!_waterLowAlertActive)
                {
                    var remainingLiters = waterPercent / 100.0f * WaterTankCapacityLiters;
                    PublishRobotAlert(new RobotAlert
                    {
                        Category = "water-low",
                        Title = "A-Rigator water tank is running low",
                        Message = $"Approximately {remainingLiters:0.0} L remaining ({waterPercent:0}%). Refill the tank soon."
                    });
                }
                _waterLowAlertActive = true;
            }
            else if (waterPercent >= WaterLowAlertRecoveryPercent)
            {
                _waterLowAlertActive = false;
            }
        }
    }

    private void PublishRobotAlert(RobotAlert alert)
    {
        MainThread.BeginInvokeOnMainThread(() =>
        {
            RobotAlerts.Insert(0, alert);
            while (RobotAlerts.Count > 30)
                RobotAlerts.RemoveAt(RobotAlerts.Count - 1);

            OnPropertyChanged(nameof(HasRobotAlerts));
            OnPropertyChanged(nameof(HasNoRobotAlerts));
            SaveRobotAlerts();
        });

        _alertNotificationService.Notify(alert);
    }

    private void ClearRobotAlerts()
    {
        RobotAlerts.Clear();
        OnPropertyChanged(nameof(HasRobotAlerts));
        OnPropertyChanged(nameof(HasNoRobotAlerts));
        SaveRobotAlerts();
    }

    private void LoadRobotAlerts()
    {
        try
        {
            var json = Preferences.Default.Get(RobotAlertHistoryPreferenceKey, string.Empty);
            if (string.IsNullOrWhiteSpace(json))
                return;

            var savedAlerts = JsonSerializer.Deserialize<List<RobotAlert>>(json);
            if (savedAlerts is null)
                return;

            foreach (var alert in savedAlerts
                .OrderByDescending(item => item.CreatedAt)
                .Take(30))
                RobotAlerts.Add(alert);
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"[RobotAlerts] Could not restore alert history: {ex.Message}");
        }
    }

    private void SaveRobotAlerts()
    {
        try
        {
            Preferences.Default.Set(
                RobotAlertHistoryPreferenceKey,
                JsonSerializer.Serialize(RobotAlerts.Take(30).ToList()));
        }
        catch (Exception ex)
        {
            System.Diagnostics.Debug.WriteLine($"[RobotAlerts] Could not save alert history: {ex.Message}");
        }
    }

    private void UpdateSmoothedBatteryPercentage()
    {
        var rawPercentage = RawBatteryPercentage;
        if (rawPercentage is null)
        {
            _smoothedBatteryPercentage = null;
            return;
        }

        // Seed immediately on the first valid reading, then ease subsequent
        // updates to avoid a jumpy dashboard while still following real changes.
        _smoothedBatteryPercentage = _smoothedBatteryPercentage is double current
            ? current + ((rawPercentage.Value - current) * BatteryDisplaySmoothingFactor)
            : rawPercentage.Value;
    }

    private async Task RefreshStatusAsync(CancellationToken cancellationToken = default)
    {
        if (!IsConnected)
            return;

        await _statusLock.WaitAsync(cancellationToken);
        try
        {
            IsRefreshing = true;
            try
            {
                _latestStatus = await _communicationService.GetStatusAsync(cancellationToken);
                if (_latestStatus?.MusicTrack is int robotMusicTrack &&
                    robotMusicTrack is >= 0 and <= 10)
                {
                    var expectedMusicFile = robotMusicTrack == 0 ? 0 : 24 + robotMusicTrack - 1;
                    if (_latestStatus.MusicFileNumber == expectedMusicFile)
                        ActiveMusicTrackIndex = robotMusicTrack;
                }
                if (!_audioVolumeDirty && _latestStatus?.AudioVolume is int reportedVolume &&
                    reportedVolume is >= 0 and <= 30)
                {
                    _audioVolume = reportedVolume;
                    OnPropertyChanged(nameof(AudioVolume));
                    OnPropertyChanged(nameof(AudioVolumeDisplay));
                    AudioVolumeStatus = $"Robot volume: {reportedVolume}/30";
                    OnPropertyChanged(nameof(AudioVolumeStatus));
                }
                ProcessRobotAlerts(_latestStatus);
                UpdateSmoothedBatteryPercentage();
                OnPropertyChanged(nameof(RobotStatus));
                OnPropertyChanged(nameof(MascotImage));
                OnPropertyChanged(nameof(ModeStatus));
                OnPropertyChanged(nameof(PumpStatus));
                OnPropertyChanged(nameof(HasBatteryReading));
                OnPropertyChanged(nameof(BatteryVoltageStatus));
                OnPropertyChanged(nameof(BatteryPercentage));
                OnPropertyChanged(nameof(BatteryProgress));
                OnPropertyChanged(nameof(BatteryStatus));
                OnPropertyChanged(nameof(BatteryIndicatorIcon));
                OnPropertyChanged(nameof(BatteryHealthLabel));
                OnPropertyChanged(nameof(BatteryEstimateNote));
                OnPropertyChanged(nameof(ObstacleDistanceStatus));
                OnPropertyChanged(nameof(WaterStatus));
                OnPropertyChanged(nameof(WaterProgress));
                OnPropertyChanged(nameof(WaterRemainingLitersStatus));
                OnPropertyChanged(nameof(WaterDistanceStatus));
                OnPropertyChanged(nameof(WaterSensorStatus));
                OnPropertyChanged(nameof(ObstacleStatus));
                OnPropertyChanged(nameof(ObstacleStopThresholdStatus));
                OnPropertyChanged(nameof(ManualControlTimeoutStatus));
                OnPropertyChanged(nameof(LineGpio14Status));
                OnPropertyChanged(nameof(LineGpio27Status));
                OnPropertyChanged(nameof(ConnectionModeLabel));
                OnPropertyChanged(nameof(ConnectionDetails));
                OnPropertyChanged(nameof(ConnectionRecoveryMessage));
                OnPropertyChanged(nameof(RemoteHealthTitle));
                OnPropertyChanged(nameof(RemoteHealthMessage));
                OnPropertyChanged(nameof(WifiSignalStatus));
                OnPropertyChanged(nameof(LastRemoteUpdateStatus));
                OnPropertyChanged(nameof(IsAutonomous));
                NotifyControlStateChanged();
            }
            catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
            {
            }
            catch (Exception)
            {
                if (!IsConnected)
                {
                    _activeMotorCommand = null;
                    _pumpRequested = false;
                    Message = "Robot connection lost. Manual controls are locked while the ESP32 safety timeout handles active outputs.";
                }
                NotifyConnectionStateChanged();
            }
        }
        finally
        {
            IsRefreshing = false;
            _statusLock.Release();
        }
    }

    private async Task<bool> SendCommandAsync(RobotControlCommand command, CancellationToken cancellationToken)
    {
        if (!IsConnected)
        {
            if (command is not RobotControlCommand.Stop and not RobotControlCommand.PumpOff and not RobotControlCommand.Heartbeat)
            {
                Message = "Robot disconnected. The robot's connection-loss safety shutdown will stop manual outputs.";
            }
            return false;
        }

        // Diagnostic override: do not block app commands based on the readiness telemetry flag.
        // Firmware command handlers retain emergency-stop and hardware safety enforcement.

        try
        {
            await _commandLock.WaitAsync(cancellationToken);
            try
            {
                if (command != RobotControlCommand.Heartbeat)
                {
                    IsCommandRunning = true;
                }

                await _communicationService.SendCommandAsync(command, cancellationToken);
            }
            finally
            {
                if (command != RobotControlCommand.Heartbeat)
                    IsCommandRunning = false;
                _commandLock.Release();
            }
            return true;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            return false;
        }
        catch (Exception)
        {
            Message = "Command failed or connection was lost. The ESP32 timeout should stop manual outputs.";
            _activeMotorCommand = null;
            _pumpRequested = false;
            NotifyControlStateChanged();
            return false;
        }
    }

    private async Task StopOutputsAfterMonitoringAsync(
        CancellationTokenSource cancellation,
        bool shouldStopManualOutputs)
    {
        try
        {
            await cancellation.CancelAsync();
            if (shouldStopManualOutputs)
            {
                await SendCommandAsync(RobotControlCommand.Stop, CancellationToken.None);
            }
        }
        finally
        {
            cancellation.Dispose();
        }
    }

    private void OnRemoteHealthChanged()
    {
        MainThread.BeginInvokeOnMainThread(() =>
        {
            OnPropertyChanged(nameof(RemoteHealthTitle));
            OnPropertyChanged(nameof(RemoteHealthMessage));
            OnPropertyChanged(nameof(WifiSignalStatus));
            OnPropertyChanged(nameof(LastRemoteUpdateStatus));
            OnPropertyChanged(nameof(ConnectionDetails));
            OnPropertyChanged(nameof(IsDisconnectedNoticeVisible));
            OnPropertyChanged(nameof(IsRemoteDisconnected));
        });
    }

    private void OnConnectionStateChanged(ConnectionState state)
    {
        MainThread.BeginInvokeOnMainThread(() =>
        {
            OnPropertyChanged(nameof(ConnectionStatus));
            OnPropertyChanged(nameof(MascotImage));
            OnPropertyChanged(nameof(ConnectionModeLabel));
            OnPropertyChanged(nameof(ConnectionDetails));
            OnPropertyChanged(nameof(IsDisconnectedNoticeVisible));
            OnPropertyChanged(nameof(ConnectionRecoveryMessage));
            OnPropertyChanged(nameof(RemoteHealthTitle));
            OnPropertyChanged(nameof(RemoteHealthMessage));
            OnPropertyChanged(nameof(WifiSignalStatus));
            OnPropertyChanged(nameof(LastRemoteUpdateStatus));
            OnPropertyChanged(nameof(IsConnected));
            OnPropertyChanged(nameof(IsConnecting));
                OnPropertyChanged(nameof(CanControl));
            OnPropertyChanged(nameof(IsControlWarningVisible));
            OnPropertyChanged(nameof(ControlAccessMessage));
            NotifyControlStateChanged();
        });
    }

    private void OnConnectivityChanged(object? sender, ConnectivityChangedEventArgs e)
    {
        MainThread.BeginInvokeOnMainThread(() =>
        {
        });
    }

    private void NotifyControlStateChanged()
    {
        OnPropertyChanged(nameof(MotorStatus));
        OnPropertyChanged(nameof(IsAutonomous));
        OnPropertyChanged(nameof(CanStartAutonomous));
        OnPropertyChanged(nameof(CanStopAutonomous));
        OnPropertyChanged(nameof(CanApplyAudioVolume));
        (ApplyAudioVolumeCommand as Command)?.ChangeCanExecute();
        OnPropertyChanged(nameof(IsTerrainModeActive));
        OnPropertyChanged(nameof(IsPathwayModeActive));
        OnPropertyChanged(nameof(CanStopPathway));
        OnPropertyChanged(nameof(TerrainBiasStatus));
        OnPropertyChanged(nameof(CanPlaySelectedPartyTrack));
        OnPropertyChanged(nameof(CanAdjustTerrainBias));
        OnPropertyChanged(nameof(CanTerrainIrrigationControl));
        OnPropertyChanged(nameof(CanStartPartyMode));
        OnPropertyChanged(nameof(IsPartySequenceRunning));
        OnPropertyChanged(nameof(CanStopTerrain));
        OnPropertyChanged(nameof(CanManualControl));
        OnPropertyChanged(nameof(IsManualTerrainModeActive));
        OnPropertyChanged(nameof(ManualTerrainStatus));
        OnPropertyChanged(nameof(IsConnected));
        OnPropertyChanged(nameof(CanControl));
        OnPropertyChanged(nameof(IsControlWarningVisible));
        OnPropertyChanged(nameof(ControlAccessMessage));
        (ForwardCommand as Command)?.ChangeCanExecute();
        (ReverseCommand as Command)?.ChangeCanExecute();
        (SteerLeftCommand as Command)?.ChangeCanExecute();
        (SteerRightCommand as Command)?.ChangeCanExecute();
        (SteerCenterCommand as Command)?.ChangeCanExecute();
        (StartManualTerrainCommand as Command)?.ChangeCanExecute();
        (StopManualTerrainCommand as Command)?.ChangeCanExecute();
        (NozzleSweepLeftCommand as Command)?.ChangeCanExecute();
        (NozzleSweepBackCommand as Command)?.ChangeCanExecute();
        (NozzleSweepRightCommand as Command)?.ChangeCanExecute();
        (NozzleSweepFullCommand as Command)?.ChangeCanExecute();
        (NozzleSweepStopCommand as Command)?.ChangeCanExecute();
        (StopCommand as Command)?.ChangeCanExecute();
        (PumpOnCommand as Command)?.ChangeCanExecute();
        (PumpOffCommand as Command)?.ChangeCanExecute();
        (ResetShieldCommand as Command)?.ChangeCanExecute();
        (RefreshCommand as Command)?.ChangeCanExecute();
        (StartAutonomousCommand as Command)?.ChangeCanExecute();
        (StopAutonomousCommand as Command)?.ChangeCanExecute();
        (StartPathwayCommand as Command)?.ChangeCanExecute();
        (StopPathwayCommand as Command)?.ChangeCanExecute();
        (StartTerrainCommand as Command)?.ChangeCanExecute();
        (TerrainBiasLeftCommand as Command)?.ChangeCanExecute();
        (TerrainBiasRightCommand as Command)?.ChangeCanExecute();
        (TerrainBiasCenterCommand as Command)?.ChangeCanExecute();
        (StopTerrainCommand as Command)?.ChangeCanExecute();
        (PlayPartyTrackCommand as Command)?.ChangeCanExecute();
        (StartRandomPartyCommand as Command)?.ChangeCanExecute();
        (StopPartyCommand as Command)?.ChangeCanExecute();
        (RetryConnectionCommand as Command)?.ChangeCanExecute();
    }

    private async Task PlaySelectedPartyTrackAsync()
    {
        if (!CanStartPartyMode || SelectedMusicTrackIndex is < 1 or > 10) return;
        await _partyCommandLock.WaitAsync();
        var musicConfirmed = false;
        try
        {
            if (!CanStartPartyMode) return;
            var requestedTrack = SelectedMusicTrackIndex;
            Message = $"Waiting for A-Rigator to confirm {MusicTrackOptions[requestedTrack]}...";
            await _communicationService.SetMusicTrackAsync(requestedTrack);
            ActiveMusicTrackIndex = requestedTrack;
            musicConfirmed = true;
            await _communicationService.SetLedEffectAsync(SelectedLedEffect);
            Message = $"A-Rigator confirmed {MusicTrackOptions[requestedTrack]} is playing.";
        }
        catch (Exception ex)
        {
            if (!musicConfirmed) ActiveMusicTrackIndex = 0;
            Message = musicConfirmed
                ? $"Music is confirmed, but the LED effect failed: {ex.Message}"
                : $"Could not confirm party playback: {ex.Message}";
        }
        finally
        {
            _partyCommandLock.Release();
        }
    }

    private async Task StartRandomPartySequenceAsync()
    {
        if (!CanStartPartyMode) return;
        _partySequenceCancellation?.Cancel();
        _partySequenceCancellation?.Dispose();
        _partySequenceCancellation = new CancellationTokenSource();
        var token = _partySequenceCancellation.Token;
        var track = Random.Shared.Next(1, 11);
        if (track == SelectedMusicTrackIndex)
            track = (track % 10) + 1;

        var partyLockAcquired = false;
        var musicConfirmed = false;
        try
        {
            await _partyCommandLock.WaitAsync(token);
            partyLockAcquired = true;
            if (!CanStartPartyMode) return;
            _isPartySequenceRunning = true;
            NotifyControlStateChanged();
            ActiveMusicTrackIndex = 0;
            Message = "Random party pick: LED flash introduction...";
            await _communicationService.SetLedEffectAsync("Flash", token);
            await Task.Delay(1200, token);
            token.ThrowIfCancellationRequested();

            Message = $"Waiting for A-Rigator to confirm {MusicTrackOptions[track]}...";
            await _communicationService.SetMusicTrackAsync(track, token);
            ActiveMusicTrackIndex = track;
            musicConfirmed = true;
            SelectedMusicTrackIndex = track;
            await _communicationService.SetLedEffectAsync("Pulse", token);
            Message = $"Random party pick confirmed · {MusicTrackOptions[track]} · Pulsing LEDs";
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested)
        {
            // Stop Party waits for this sequence to release the command lock,
            // then sends the authoritative silent-stop command.
        }
        catch (Exception ex)
        {
            if (!musicConfirmed) ActiveMusicTrackIndex = 0;
            Message = musicConfirmed
                ? $"Music is confirmed, but the random party LED effect failed: {ex.Message}"
                : $"Random party pick failed: {ex.Message}";
            if (!musicConfirmed)
            {
                try
                {
                    await _communicationService.SetMusicTrackAsync(0, CancellationToken.None);
                    await _communicationService.SetLedEffectAsync("Off", CancellationToken.None);
                }
                catch { }
            }
            else
            {
                // Keep the confirmed song playing; only best-effort reset the lights.
                try { await _communicationService.SetLedEffectAsync("Off", CancellationToken.None); }
                catch { }
            }
        }
        finally
        {
            _isPartySequenceRunning = false;
            NotifyControlStateChanged();
            if (partyLockAcquired) _partyCommandLock.Release();
        }
    }

    private async Task StopPartyModeAsync()
    {
        _partySequenceCancellation?.Cancel();
        if (!CanControl) return;
        await _partyCommandLock.WaitAsync();
        try
        {
            await _communicationService.SetMusicTrackAsync(0, CancellationToken.None);
            ActiveMusicTrackIndex = 0;
            await _communicationService.SetLedEffectAsync("Off", CancellationToken.None);
            Message = "Party Mode stopped. A-Rigator confirmed music off and LEDs off.";
        }
        catch (Exception ex)
        {
            Message = $"Party Mode stop command failed: {ex.Message}";
        }
        finally
        {
            _isPartySequenceRunning = false;
            NotifyControlStateChanged();
            _partyCommandLock.Release();
        }
    }

    private async Task LoadExperienceSettingsAsync()
    {
        try
        {
            try { await _accountService.InitializeSessionAsync(); } catch { }
            var settings = await _experienceSettingsService.LoadAsync();
            await MainThread.InvokeOnMainThreadAsync(() =>
            {
                _loadingExperienceSettings = true;
                SelectedMusicTrackIndex = settings.MusicTrack;
                SelectedLedEffect = settings.LedEffect;
                _loadingExperienceSettings = false;
            });
            if (IsAutonomous) await ApplyExperienceSettingsToRobotAsync();
        }
        catch
        {
            _loadingExperienceSettings = false;
        }
    }

    private async Task SaveExperienceSettingsAsync()
    {
        var settings = new RobotExperienceSettings
        {
            MusicTrack = SelectedMusicTrackIndex,
            LedEffect = SelectedLedEffect,
            UpdatedAt = DateTimeOffset.UtcNow
        };
        await _experienceSettingsService.SaveAsync(settings);
        if (IsAutonomous) await ApplyExperienceSettingsToRobotAsync();
    }

    private async Task ApplyExperienceSettingsToRobotAsync()
    {
        if (!CanControl || !IsAutonomous) return;
        try
        {
            await _communicationService.SetMusicTrackAsync(SelectedMusicTrackIndex);
            ActiveMusicTrackIndex = SelectedMusicTrackIndex;
            await _communicationService.SetLedEffectAsync(SelectedLedEffect);
        }
        catch (Exception ex)
        {
            Message = $"Robot entertainment settings could not be applied: {ex.Message}";
        }
    }

    private async Task StopExperienceOutputsAsync()
    {
        if (!CanControl) return;
        try
        {
            await _communicationService.SetMusicTrackAsync(0);
            ActiveMusicTrackIndex = 0;
            await _communicationService.SetLedEffectAsync("Off");
        }
        catch
        {
            // Firmware stop handlers remain authoritative for safety.
        }
    }

    private bool SetField<T>(ref T field, T value, [CallerMemberName] string? propertyName = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value))
        {
            return false;
        }

        field = value;
        OnPropertyChanged(propertyName);
        return true;
    }

    private void OnPropertyChanged([CallerMemberName] string? propertyName = null)
    {
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
    }
}
