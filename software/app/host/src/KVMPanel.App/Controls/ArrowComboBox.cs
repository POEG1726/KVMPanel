using Microsoft.UI.Input;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace KVMPanel.App.Controls;

/// <summary>
/// A combo box whose box and drop-down items always show the arrow cursor. WinUI leaves the cursor of an element
/// without its own cursor to whatever was set last, so an item could keep the text cursor (I-beam) of an input box
/// the drop-down covers; here every part names its cursor itself.
/// </summary>
public sealed partial class ArrowComboBox : ComboBox
{
    public ArrowComboBox()
    {
        ProtectedCursor = InputSystemCursor.Create(InputSystemCursorShape.Arrow);
        // App.xaml's implicit ComboBox style is keyed by the exact type, so its one setter is repeated here.
        MaxDropDownHeight = 240;
    }

    protected override DependencyObject GetContainerForItemOverride() => new ArrowComboBoxItem();

    protected override bool IsItemItsOwnContainerOverride(object item) => item is ArrowComboBoxItem;
}

/// <summary>A drop-down row with the arrow cursor.</summary>
public sealed partial class ArrowComboBoxItem : ComboBoxItem
{
    public ArrowComboBoxItem() => ProtectedCursor = InputSystemCursor.Create(InputSystemCursorShape.Arrow);
}
