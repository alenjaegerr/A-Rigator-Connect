namespace A_Rigator_Controller.Views;

public partial class PartyModePage : ContentPage
{
    public PartyModePage(ViewModels.DashboardViewModel viewModel)
    {
        InitializeComponent();
        BindingContext = viewModel;
        Shell.SetTabBarIsVisible(this, false);
    }
}
