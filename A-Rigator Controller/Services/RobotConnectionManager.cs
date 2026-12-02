using A_Rigator_Controller.Models;
using Microsoft.Maui.Storage;

namespace A_Rigator_Controller.Services;

/// <summary>
/// Coordinates the selected robot communication path. BLE and Remote IoT are
/// explicit user choices; this manager never silently switches transports.
/// </summary>
public sealed class RobotConnectionManager : IRobotCommunicationService
{
    private readonly IReadOnlyList<IRobotTransport> _transports;
    private IRobotTransport? _activeTransport;
    private ConnectionState _connectionState = ConnectionState.Disconnected;
    private bool _hasConnectedSuccessfully;
    private IRemoteRobotHealth? RemoteHealth => _transports.OfType<IRemoteRobotHealth>().FirstOrDefault();

    private RobotConnectionMode _preferredConnectionMode =
        Enum.TryParse<RobotConnectionMode>(
            Preferences.Get("arigator_preferred_connection_mode", "BLE"),
            true,
            out var savedMode) && savedMode is RobotConnectionMode.BLE or RobotConnectionMode.IoT
                ? savedMode
                : RobotConnectionMode.BLE;

    public RobotConnectionManager(IEnumerable<IRobotTransport> transports)
    {
        _transports = transports.ToArray();
        foreach (var transport in _transports)
        {
            transport.ConnectionStateChanged += state => OnTransportConnectionStateChanged(transport, state);
            if (transport is IRemoteRobotHealth remoteHealth)
                remoteHealth.HealthChanged += OnRemoteHealthChanged;
        }
    }

    public ConnectionState ConnectionState => _connectionState;

    public bool IsRemoteBrokerConnected => RemoteHealth?.IsBrokerConnected == true;

    public bool IsRemoteRobotResponsive => RemoteHealth?.IsRobotResponsive == true;

    public DateTimeOffset? LastRemoteTelemetryAt => RemoteHealth?.LastTelemetryAt;

    public RobotConnectionMode PreferredConnectionMode
    {
        get => _preferredConnectionMode;
        set
        {
            if (value is not RobotConnectionMode.BLE and not RobotConnectionMode.IoT ||
                _preferredConnectionMode == value)
                return;

            _preferredConnectionMode = value;
            Preferences.Set("arigator_preferred_connection_mode", value.ToString());
            _activeTransport = null;
            _hasConnectedSuccessfully = false;
            SetConnectionState(ConnectionState.Disconnected);
        }
    }

    public event Action<ConnectionState>? ConnectionStateChanged;

    public event Action? RemoteHealthChanged;

    private void OnRemoteHealthChanged() => RemoteHealthChanged?.Invoke();

    public async Task<bool> CheckAvailabilityAsync(CancellationToken cancellationToken = default)
    {
        var transport = GetPreferredTransport();
        if (transport is null) return false;

        try
        {
            var available = await transport.CheckAvailabilityAsync(cancellationToken);
            if (available) _activeTransport = transport;
            return available;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            throw;
        }
        catch
        {
            return false;
        }
    }

    public Task ConnectAsync(CancellationToken cancellationToken = default) =>
        ConnectPreferredTransportAsync(cancellationToken);

    public async Task DisconnectAsync(CancellationToken cancellationToken = default)
    {
        if (_activeTransport is not null)
            await _activeTransport.DisconnectAsync(cancellationToken);

        _activeTransport = null;
        _hasConnectedSuccessfully = false;
        SetConnectionState(ConnectionState.Disconnected);
    }

    /// <summary>
    /// Hands off through the transport that is active in the current mode:
    /// BLE for Local -> Remote, MQTT for Remote -> Local.
    /// </summary>
    public async Task SwitchConnectionModeAsync(
        RobotConnectionMode mode,
        CancellationToken cancellationToken = default)
    {
        if (mode is not RobotConnectionMode.BLE and not RobotConnectionMode.IoT)
            throw new ArgumentOutOfRangeException(nameof(mode));
        var destinationKind = mode == RobotConnectionMode.BLE
            ? RobotTransportKind.Local
            : RobotTransportKind.Remote;
        var connectedSource = _activeTransport is { ConnectionState: ConnectionState.Connected }
            ? _activeTransport
            : _transports.FirstOrDefault(t => t.ConnectionState == ConnectionState.Connected);
        if (_preferredConnectionMode == mode &&
            (connectedSource is null || connectedSource.TransportKind == destinationKind))
            return;

        var local = _transports.FirstOrDefault(t => t.TransportKind == RobotTransportKind.Local);
        var remote = _transports.FirstOrDefault(t => t.TransportKind == RobotTransportKind.Remote);
        // The live transport is more trustworthy than a possibly stale saved
        // phone preference. This also recovers when dashboard preference and
        // firmware-reported mode temporarily disagree.
        var switchingFromLocal = connectedSource is not null
            ? connectedSource.TransportKind == RobotTransportKind.Local
            : _preferredConnectionMode == RobotConnectionMode.BLE;
        var source = connectedSource ?? (switchingFromLocal ? local : remote);
        var command = mode == RobotConnectionMode.BLE
            ? RobotControlCommand.SwitchLocal
            : RobotControlCommand.SwitchRemote;

        if (source is null)
            throw new InvalidOperationException(
                switchingFromLocal
                    ? "Bluetooth control is unavailable in this app build."
                    : "Remote IoT control is unavailable in this app build.");

        // Send the request over the currently active transport. The ESP32
        // acknowledges first, then performs its ordered radio transition.
        if (source.ConnectionState != ConnectionState.Connected)
            await source.ConnectAsync(cancellationToken);
        await source.SendCommandAsync(command, cancellationToken);

        // The request has been handed to the currently active transport. Update
        // the preferred destination immediately so the dashboard and reconnect
        // logic follow the user's choice while the ESP32 performs its handoff.
        _preferredConnectionMode = mode;
        Preferences.Set("arigator_preferred_connection_mode", mode.ToString());
        _activeTransport = null;
        _hasConnectedSuccessfully = false;
        SetConnectionState(ConnectionState.Disconnected);

        // Firmware provides a 900 ms acknowledgement grace period before
        // shutting down the source radio/client. Allow a little extra time.
        // The dashboard displays a transition overlay during this handoff.
        await Task.Delay(TimeSpan.FromMilliseconds(1200));

        try
        {
            await source.DisconnectAsync(CancellationToken.None);
        }
        catch
        {
            // The destination transport is authoritative after the robot has
            // accepted the transition; stale source cleanup must not block it.
        }

    }

    public async Task<RobotStatus?> GetStatusAsync(CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        var status = await transport.GetStatusAsync(cancellationToken);
        if (status is null)
        {
            _activeTransport = null;
            SetConnectionState(ConnectionState.Disconnected);
            return null;
        }

        // Keep the connection mode reported by the ESP32; do not infer it from app preference.
        SetConnectionState(ConnectionState.Connected);
        return status;
    }

    public async Task SendCommandAsync(
        RobotControlCommand command,
        CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.SendCommandAsync(command, cancellationToken);
    }

    public async Task ApplyIrrigationProfileAsync(
        IrrigationProfile profile,
        CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.ApplyIrrigationProfileAsync(profile, cancellationToken);
    }

    public async Task SetAudioVolumeAsync(int volume, CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.SetAudioVolumeAsync(volume, cancellationToken);
    }

    public async Task SetLedOutputAsync(bool enabled, CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.SetLedOutputAsync(enabled, cancellationToken);
    }

    public async Task SetMusicTrackAsync(int track, CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.SetMusicTrackAsync(track, cancellationToken);
    }

    public async Task SetLedEffectAsync(string effect, CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.SetLedEffectAsync(effect, cancellationToken);
    }

    public async Task ApplyHardwareConfigurationAsync(RobotHardwareConfiguration configuration, CancellationToken cancellationToken = default)
    {
        ArgumentNullException.ThrowIfNull(configuration);
        configuration.Validate();
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.ApplyHardwareConfigurationAsync(configuration, cancellationToken);
    }

    public async Task StartManualIrrigationAsync(CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.StartManualIrrigationAsync(cancellationToken);
    }

    public async Task StopManualIrrigationAsync(CancellationToken cancellationToken = default)
    {
        var transport = await GetActiveTransportAsync(cancellationToken);
        await transport.StopManualIrrigationAsync(cancellationToken);
    }

    public void SetRobotAddress(string address)
    {
        _transports.FirstOrDefault(transport => transport.TransportKind == RobotTransportKind.Local)
            ?.SetRobotAddress(address);
    }

    private IRobotTransport? GetPreferredTransport() =>
        _transports.FirstOrDefault(transport =>
            PreferredConnectionMode == RobotConnectionMode.IoT
                ? transport.TransportKind == RobotTransportKind.Remote
                : transport.TransportKind == RobotTransportKind.Local);

    private async Task<IRobotTransport> GetActiveTransportAsync(CancellationToken cancellationToken)
    {
        var preferred = GetPreferredTransport();
        if (preferred is null)
            throw new InvalidOperationException("The selected connection mode is unavailable.");

        if (ReferenceEquals(_activeTransport, preferred) &&
            preferred.ConnectionState == ConnectionState.Connected)
        {
            if (preferred.TransportKind == RobotTransportKind.Local)
                await preferred.ConnectAsync(cancellationToken);

            return preferred;
        }

        return await ConnectPreferredTransportAsync(cancellationToken);
    }

    private async Task<IRobotTransport> ConnectPreferredTransportAsync(CancellationToken cancellationToken)
    {
        SetConnectionState(_hasConnectedSuccessfully
            ? ConnectionState.Reconnecting
            : ConnectionState.Connecting);
        var transport = GetPreferredTransport();

        try
        {
            if (transport is null || !await transport.CheckAvailabilityAsync(cancellationToken))
            {
                throw new InvalidOperationException(
                    PreferredConnectionMode == RobotConnectionMode.BLE
                        ? "BLE mode is selected. Pair with A-Rigator over Bluetooth first, then keep the robot nearby."
                        : "Remote mode is selected, but the configured IoT connection is not available.");
            }

            if (transport.ConnectionState != ConnectionState.Connected)
                await transport.ConnectAsync(cancellationToken);

            _activeTransport = transport;
            _hasConnectedSuccessfully = true;
            SetConnectionState(ConnectionState.Connected);
            return transport;
        }
        catch (OperationCanceledException) when (cancellationToken.IsCancellationRequested)
        {
            SetConnectionState(ConnectionState.Disconnected);
            throw;
        }
        catch
        {
            _activeTransport = null;
            // Keep the session in a recoverable state. DashboardViewModel's
            // monitor retries the preferred transport until it reconnects.
            SetConnectionState(_hasConnectedSuccessfully
                ? ConnectionState.Reconnecting
                : ConnectionState.Disconnected);
            throw;
        }
    }

    private void OnTransportConnectionStateChanged(IRobotTransport transport, ConnectionState state)
    {
        if (ReferenceEquals(transport, _activeTransport))
            SetConnectionState(state);
    }

    private void SetConnectionState(ConnectionState state)
    {
        if (_connectionState == state) return;
        _connectionState = state;
        ConnectionStateChanged?.Invoke(state);
    }
}
