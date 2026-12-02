using A_Rigator_Controller.Models;

namespace A_Rigator_Controller.Services;

public sealed class UnavailableRobotCommunicationService : IRobotCommunicationService
{
    public ConnectionState ConnectionState => ConnectionState.Disconnected;

    public RobotConnectionMode PreferredConnectionMode { get; set; } = RobotConnectionMode.BLE;

    public bool IsRemoteBrokerConnected => false;

    public bool IsRemoteRobotResponsive => false;

    public DateTimeOffset? LastRemoteTelemetryAt => null;

    public event Action? RemoteHealthChanged
    {
        add { }
        remove { }
    }

    public event Action<ConnectionState>? ConnectionStateChanged;

    public Task<bool> CheckAvailabilityAsync(CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        return Task.FromResult(false);
    }

    public Task ConnectAsync(CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        return Task.CompletedTask;
    }

    public Task DisconnectAsync(CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        return Task.CompletedTask;
    }

    public Task SwitchConnectionModeAsync(RobotConnectionMode mode, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task<RobotStatus?> GetStatusAsync(CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        return Task.FromResult<RobotStatus?>(null);
    }

    public Task ApplyIrrigationProfileAsync(IrrigationProfile profile, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        ArgumentNullException.ThrowIfNull(profile);
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task ApplyHardwareConfigurationAsync(RobotHardwareConfiguration configuration, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        ArgumentNullException.ThrowIfNull(configuration);
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task SetAudioVolumeAsync(int volume, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task SetLedOutputAsync(bool enabled, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task SetMusicTrackAsync(int track, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task SetLedEffectAsync(string effect, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        ArgumentException.ThrowIfNullOrWhiteSpace(effect);
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task StartManualIrrigationAsync(CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public Task StopManualIrrigationAsync(CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        throw new InvalidOperationException("Robot communication is unavailable.");
    }

    public void SetRobotAddress(string address) { }

    public Task SendCommandAsync(RobotControlCommand command, CancellationToken cancellationToken = default)
    {
        cancellationToken.ThrowIfCancellationRequested();
        throw new InvalidOperationException("Robot controls are unavailable.");
    }
}
