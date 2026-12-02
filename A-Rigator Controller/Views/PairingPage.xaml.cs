using System.ComponentModel;
using A_Rigator_Controller.ViewModels;

namespace A_Rigator_Controller.Views;

public partial class PairingPage : ContentPage
{
    public PairingPage(PairingViewModel viewModel)
    {
        InitializeComponent();
        Shell.SetTabBarIsVisible(this, false);
        BindingContext = viewModel;
        viewModel.PropertyChanged += OnPairingViewModelPropertyChanged;
        viewModel.DashboardPreviewRequested += (_, _) =>
        {
            if (DashboardPreviewRequested is not null)
                DashboardPreviewRequested.Invoke(this, EventArgs.Empty);
            else if (Shell.Current is AppShell shell)
                _ = shell.ShowDashboardAsync();
        };
        viewModel.RemoteWifiSetupRequested += (_, _) =>
        {
            if (RemoteWifiSetupRequested is not null)
                RemoteWifiSetupRequested.Invoke(this, EventArgs.Empty);
            else if (Shell.Current is AppShell shell)
                _ = shell.BeginWifiReplacementFlowAsync();
        };
        viewModel.NotNowRequested += (_, _) =>
        {
            if (NotNowRequested is not null)
                NotNowRequested.Invoke(this, EventArgs.Empty);
            else if (Shell.Current is AppShell shell)
                _ = shell.ShowDashboardAsync();
        };
    }

    private async void OnPairingViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName != nameof(PairingViewModel.SetupStepLabel))
            return;

        await SetupStage.FadeTo(0, 90, Easing.CubicInOut);
        await SetupStage.FadeTo(1, 180, Easing.CubicInOut);
    }

    public event EventHandler? DashboardPreviewRequested;

    public event EventHandler? RemoteWifiSetupRequested;

    public event EventHandler? NotNowRequested;

    public void StartNewPairingFlow(bool isRemoteSetup = false)
    {
        ((PairingViewModel)BindingContext).StartNewPairingFlow(isRemoteSetup);
    }

    public void ResetToFirstTimeOnboarding()
    {
        ((PairingViewModel)BindingContext).ResetToFirstTimeOnboarding();
    }

    public Task BeginDiscoveryFlowAsync(bool isRemoteSetup)
    {
        return ((PairingViewModel)BindingContext).BeginDiscoveryFlowAsync(isRemoteSetup);
    }

    public Task BeginWifiReplacementFlowAsync()
    {
        return ((PairingViewModel)BindingContext).BeginWifiReplacementFlowAsync();
    }


}
