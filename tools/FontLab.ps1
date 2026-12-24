param([switch]$Check)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'dist\font-preview.exe'
$binary = Get-Item -LiteralPath $exe -ErrorAction SilentlyContinue
$inputs = Get-ChildItem -LiteralPath "$root\src","$root\native","$root\package.blood","$root\package.lock" -File
if (!$Check -and (!$binary -or ($inputs | Where-Object { $_.LastWriteTimeUtc -gt $binary.LastWriteTimeUtc }))) {
    Push-Location $root
    try {
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $exe))
        blood build fontlab.main --release -o $exe
        if ($LASTEXITCODE) { throw 'Font Lab build failed' }
    } finally { Pop-Location }
}

[xml]$markup = @'
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
 Title="PicPaster Font Lab" Width="342" Height="660" MinHeight="440" MinWidth="310"
 Background="#10141D" Foreground="#F2F6FF" FontFamily="Segoe UI" FontSize="14"
 Topmost="True" WindowStartupLocation="Manual">
 <Window.Resources>
  <Style TargetType="Button">
   <Setter Property="Foreground" Value="White"/>
   <Setter Property="Background" Value="#263246"/>
   <Setter Property="Padding" Value="12,8"/>
   <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="Button">
    <Border Name="Face" Background="{TemplateBinding Background}" CornerRadius="9" Padding="{TemplateBinding Padding}">
     <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"/>
    </Border>
    <ControlTemplate.Triggers>
     <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="Face" Property="Background" Value="#345AA1"/></Trigger>
     <Trigger Property="IsPressed" Value="True"><Setter TargetName="Face" Property="Background" Value="#184399"/></Trigger>
    </ControlTemplate.Triggers>
   </ControlTemplate></Setter.Value></Setter>
  </Style>
  <Style TargetType="ListBoxItem">
   <Setter Property="Foreground" Value="#EDF1FA"/>
   <Setter Property="Template"><Setter.Value><ControlTemplate TargetType="ListBoxItem">
    <Border Name="Row" CornerRadius="6" Padding="10,6" Background="Transparent"><ContentPresenter/></Border>
    <ControlTemplate.Triggers>
     <Trigger Property="IsMouseOver" Value="True"><Setter TargetName="Row" Property="Background" Value="#283347"/></Trigger>
     <Trigger Property="IsSelected" Value="True"><Setter TargetName="Row" Property="Background" Value="#2A57AB"/></Trigger>
    </ControlTemplate.Triggers>
   </ControlTemplate></Setter.Value></Setter>
  </Style>
 </Window.Resources>
 <DockPanel Margin="16">
  <StackPanel DockPanel.Dock="Top">
   <TextBlock Text="Font Lab" FontSize="22" FontWeight="SemiBold"/>
   <TextBlock Text="Live preview   /   Changes are temporary" Foreground="#9FACBF" FontSize="12" Margin="0,3,0,14"/>
   <UniformGrid Columns="3" Margin="0,0,0,12">
    <RadioButton Name="UI" Content="Interface" Foreground="White" IsChecked="True"/>
    <RadioButton Name="Keys" Content="Keys" Foreground="White"/>
    <RadioButton Name="Both" Content="Both" Foreground="White"/>
   </UniformGrid>
   <TextBlock Name="Current" TextWrapping="Wrap" Foreground="#A9CAFF" Margin="0,0,0,12"/>
   <TextBlock Name="Count" Foreground="#A1ACBE" FontSize="12" Margin="0,0,0,5"/>
   <TextBox Name="Search" Background="#1C2534" BorderBrush="#425674" Foreground="White" CaretBrush="White" Padding="8,6"/>
  </StackPanel>
  <StackPanel DockPanel.Dock="Bottom">
   <CheckBox Name="Compare" Foreground="White" Content="Compare with original Google Sans" Margin="0,0,0,12"/>
   <Grid><Grid.ColumnDefinitions><ColumnDefinition/><ColumnDefinition Width="1.6*"/></Grid.ColumnDefinitions>
    <Button Name="Reset" Content="Reset" Margin="0,0,6,0"/>
    <Button Name="Popup" Content="Preview popup" Grid.Column="1" Background="#275BC5"/>
   </Grid>
  </StackPanel>
  <ListBox Name="Families" Margin="0,8,0,12" Background="#171E2B" Foreground="#EDF1FA" BorderThickness="0" Padding="3" ScrollViewer.HorizontalScrollBarVisibility="Disabled"/>
 </DockPanel>
</Window>
'@
$window = [Windows.Markup.XamlReader]::Load([Xml.XmlNodeReader]::new($markup))
foreach ($name in 'UI','Keys','Both','Current','Count','Search','Families','Reset','Popup','Compare') {
    Set-Variable -Name $name -Value $window.FindName($name)
}
$window.Left = [Windows.SystemParameters]::WorkArea.Left + 16
$window.Top = [Windows.SystemParameters]::WorkArea.Top + 24
$window.Height = [Math]::Min(660, [Windows.SystemParameters]::WorkArea.Height - 48)
$fonts = [string[]]@([Windows.Media.Fonts]::SystemFontFamilies | ForEach-Object { $_.Source } | Sort-Object -Unique)
$state = @{ Sans = '-'; Keys = '-'; Popup = 0; Updating = $false }
$utf8 = [Text.UTF8Encoding]::new($false)
$file = [IO.Path]::GetTempFileName()
function Publish-FontPreview {
    $a = $state.Sans
    $b = $state.Keys
    $labelA = if ($a -eq '-') { 'Google Sans' } else { $a }
    $labelB = if ($b -eq '-') { 'Google Sans Bold' } else { $b }
    $Current.Text = "UI       $labelA" + [Environment]::NewLine + "Keys   $labelB"
    if ($Compare.IsChecked) { $a = '-'; $b = '-' }
    $line = @($a, $b, $state.Popup) -join [char]9
    [IO.File]::WriteAllText($file, $line, $utf8)
}
function Update-FontList {
    $state.Updating = $true
    try {
        $q = $Search.Text.Trim()
        $Families.ItemsSource = [string[]]@($fonts | Where-Object { $_.IndexOf($q,[StringComparison]::OrdinalIgnoreCase) -ge 0 })
        $Count.Text = "Search installed fonts   /   $($Families.Items.Count)"
        $active = if ($Keys.IsChecked) { $state.Keys } else { $state.Sans }
        if ($Both.IsChecked -and $state.Sans -ne $state.Keys) { $active = '-' }
        $Families.SelectedIndex = $Families.Items.IndexOf($active)
        if ($Families.SelectedIndex -ge 0) { $Families.ScrollIntoView($active) }
    } finally { $state.Updating = $false }
}
$Families.Add_SelectionChanged({
    if ($state.Updating -or $null -eq $Families.SelectedItem) { return }
    if (!$Keys.IsChecked) { $state.Sans = $Families.SelectedItem }
    if (!$UI.IsChecked) { $state.Keys = $Families.SelectedItem }
    $Compare.IsChecked = $false
    Publish-FontPreview
})
$Search.Add_TextChanged({ Update-FontList })
$Search.Add_PreviewKeyDown({
    param($sender, $eventArgs)
    if ($eventArgs.Key -in 'Down','Enter','Return','Up' -and $Families.Items.Count) {
        $eventArgs.Handled = $true
        $Families.SelectedIndex = if ($eventArgs.Key -eq 'Up') { $Families.Items.Count - 1 } else { 0 }
        $Families.ScrollIntoView($Families.SelectedItem)
        $Families.UpdateLayout()
        $item = $Families.ItemContainerGenerator.ContainerFromIndex($Families.SelectedIndex)
        if ($item) { [void]$item.Focus() }
    }
})
foreach ($mode in $UI,$Keys,$Both) { $mode.Add_Checked({ Update-FontList }) }
$Compare.Add_Click({ Publish-FontPreview })
$Reset.Add_Click({
    $state.Sans = '-'
    $state.Keys = '-'
    $Compare.IsChecked = $false
    $Search.Clear()
    Update-FontList
    Publish-FontPreview
})
$Popup.Add_Click({ $state.Popup++; Publish-FontPreview })
$preview = $null
try {
    Update-FontList
    Publish-FontPreview
    if ($Check) {
        if ($fonts.Count -lt 2) { throw 'No system fonts found' }
        $Families.SelectedIndex = 0
        $Keys.IsChecked = $true
        $Families.SelectedIndex = 1
        if ([IO.File]::ReadAllText($file) -ne (@($fonts[0],$fonts[1],0) -join [char]9)) { throw 'Role selection failed' }
        $Both.IsChecked = $true
        $Search.Text = 'Segoe UI'
        $Families.SelectedIndex = 0
        if ($state.Sans -ne $state.Keys -or $state.Sans -notlike '*Segoe UI*') { throw 'Search failed' }
        $Compare.IsChecked = $true
        Publish-FontPreview
        if ([IO.File]::ReadAllText($file) -ne (@('-','-',0) -join [char]9)) { throw 'Compare failed' }
        $Popup.RaiseEvent([Windows.RoutedEventArgs]::new([Windows.Controls.Button]::ClickEvent))
        $Reset.RaiseEvent([Windows.RoutedEventArgs]::new([Windows.Controls.Button]::ClickEvent))
        if ($state.Popup -ne 1 -or $state.Sans -ne '-' -or $state.Keys -ne '-') { throw 'Reset failed' }
        Write-Output "OK: $($fonts.Count) families, search, independent roles, both, compare, popup and reset"
        return
    }
    $launch = [Diagnostics.ProcessStartInfo]::new($exe, ('--font-lab "' + $file + '"'))
    $launch.UseShellExecute = $false
    $launch.CreateNoWindow = $true
    $launch.WorkingDirectory = $root
    $preview = [Diagnostics.Process]::Start($launch)
    $timer = [Windows.Threading.DispatcherTimer]::new()
    $timer.Interval = [TimeSpan]::FromMilliseconds(250)
    $timer.Add_Tick({ if ($preview.HasExited) { $window.Close() } })
    $timer.Start()
    $window.Add_ContentRendered({ [void]$Search.Focus() })
    [void]$window.ShowDialog()
    $timer.Stop()
    if ($preview.HasExited -and $preview.ExitCode -ne 0) {
        throw "Preview exited with code $($preview.ExitCode)"
    }
} finally {
    if ($preview -and !$preview.HasExited) {
        [IO.File]::WriteAllText($file, 'quit', $utf8)
        [void]$preview.WaitForExit(2000)
    }
    Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
}
