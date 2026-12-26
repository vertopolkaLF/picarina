using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Interop;
using System.Windows.Markup;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Xml.Linq;
using Microsoft.Win32;

namespace Picarina.Studio {
    static class UI {
        static readonly Dictionary<string, Geometry> Icons = new Dictionary<string, Geometry>();
        static readonly Assembly Assembly = typeof(UI).Assembly;
        internal static readonly string Directory = AppDomain.CurrentDomain.BaseDirectory;
        internal static FontFamily Font;

        internal static void Initialize(Application app) {
            using var xaml = Assembly.GetManifestResourceStream("theme.xaml");
            app.Resources = (ResourceDictionary)XamlReader.Load(xaml);
            using var svg = Assembly.GetManifestResourceStream("icons.svg");
            foreach (var symbol in XElement.Load(svg).Elements()) {
                var geo = Geometry.Parse("F1 " + (string)symbol.Elements().First().Attribute("d"));
                geo.Freeze();
                Icons.Add((string)symbol.Attribute("id"), geo);
            }
            app.Resources["DropdownGlyph"] = Icons["down_small"];
            var fonts = Path.Combine(Directory, @"assets\fonts");
            if (!System.IO.Directory.Exists(fonts))
                fonts = Path.GetFullPath(Path.Combine(Directory, @"..\assets\fonts"));
            Font = System.IO.Directory.Exists(fonts) ? new FontFamily(new Uri(fonts + "\\"), "./#Google Sans, Segoe UI")
                                                      : new FontFamily("Segoe UI");
        }

        internal static Brush B(string name) => (Brush)Application.Current.Resources[name];
        internal static SolidColorBrush BrushOf(string hex) => new SolidColorBrush(ParseColor(hex));
        internal static Color ParseColor(string hex) => (Color)ColorConverter.ConvertFromString(hex);
        internal static string Hex(Color color) => $"#{color.R:X2}{color.G:X2}{color.B:X2}";
        internal static int Clamp(int value, int min, int max) => Math.Max(min, Math.Min(max, value));
        internal static double Clamp(double value, double min, double max) => Math.Max(min, Math.Min(max, value));
        internal static int Number(TextBox field, int min, int max) {
            if (!int.TryParse(field.Text, out var n) || n < min || n > max) {
                field.Focus();
                field.SelectAll();
                throw new ArgumentException($"Enter a number from {min:N0} to {max:N0}.");
            }
            return n;
        }
        internal static string ChooseColor(string initial) {
            using var d = new System.Windows.Forms.ColorDialog {
                FullOpen = true,
                AnyColor = true,
                Color = System.Drawing.ColorTranslator.FromHtml(initial)
            };
            return d.ShowDialog() == System.Windows.Forms.DialogResult.OK
                ? $"#{d.Color.R:X2}{d.Color.G:X2}{d.Color.B:X2}" : initial;
        }

        internal static FrameworkElement Icon(string name, double size = 18) {
            var path = new System.Windows.Shapes.Path {
                Data = Icons[name],
                Width = 24,
                Height = 24,
                Stretch = Stretch.None,
                IsHitTestVisible = false
            };
            path.SetBinding(System.Windows.Shapes.Shape.FillProperty, new System.Windows.Data.Binding {
                RelativeSource = new System.Windows.Data.RelativeSource(System.Windows.Data.RelativeSourceMode.FindAncestor, typeof(Control), 1),
                Path = new PropertyPath(Control.ForegroundProperty)
            });
            return new Viewbox { Child = path, Width = size, Height = size, IsHitTestVisible = false };
        }

        internal static TextBlock Label(string text, double size = 13, string tone = "Ink", bool bold = false) =>
            new TextBlock {
                Text = text,
                FontSize = size,
                Foreground = B(tone),
                Margin = new Thickness(4, 3, 4, 3),
                TextWrapping = TextWrapping.Wrap,
                FontWeight = bold ? FontWeights.SemiBold : FontWeights.Normal,
                VerticalAlignment = VerticalAlignment.Center
            };
        internal static TextBlock Heading(string text) {
            var h = Label(text, 15, "Ink", true);
            h.Margin = new Thickness(4, 14, 4, 7);
            return h;
        }
        internal static TextBox Input(string text = "", double width = double.NaN, bool multiline = false) =>
            new TextBox {
                Text = text ?? "",
                Width = width,
                AcceptsReturn = multiline,
                TextWrapping = multiline ? TextWrapping.Wrap : TextWrapping.NoWrap,
                VerticalContentAlignment = multiline ? VerticalAlignment.Top : VerticalAlignment.Center,
                VerticalScrollBarVisibility = multiline ? ScrollBarVisibility.Auto : ScrollBarVisibility.Hidden,
                MinHeight = multiline ? 92 : 32
            };
        internal static CheckBox Check(string text, bool value = false) => new CheckBox {
            Content = text,
            IsChecked = value
        };
        internal static ComboBox Choice(IEnumerable<string> choices, int index = 0, double width = double.NaN) {
            var c = new ComboBox { ItemsSource = choices.ToArray(), Width = width };
            c.SelectedIndex = Clamp(index, 0, c.Items.Count - 1);
            return c;
        }
        internal static Button Btn(string title, Action run, string icon = null, bool primary = false, string tip = null) {
            var button = new Button();
            if (icon == null)
                button.Content = title;
            else {
                var content = Row(Icon(icon));
                if (!string.IsNullOrEmpty(title))
                    content.Children.Add(new TextBlock {
                        Text = title,
                        Margin = new Thickness(7, 0, 0, 0),
                        VerticalAlignment = VerticalAlignment.Center
                    });
                else
                    button.Padding = new Thickness(7);
                button.Content = content;
            }
            if (primary)
                Primary(button);
            if (tip != null)
                button.ToolTip = tip;
            AutomationProperties.SetName(button, string.IsNullOrEmpty(title) ? tip ?? icon : title);
            button.Click += (_, e) => {
                e.Handled = true;
                Try(run, System.Windows.Window.GetWindow(button));
            };
            return button;
        }
        internal static void Primary(Button b) {
            b.Background = B("Accent");
            b.Foreground = B("Base");
            b.FontWeight = FontWeights.SemiBold;
        }
        internal static void Try(Action run, Window owner = null) {
            try { run(); } catch (OperationCanceledException) { } catch (Exception ex) { Error(ex, owner); }
        }
        internal static void Error(Exception ex, Window owner = null) {
            var message = ex.GetBaseException().Message;
            if (owner?.IsVisible == true)
                MessageBox.Show(owner, message, "Picarina", MessageBoxButton.OK, MessageBoxImage.Warning);
            else
                MessageBox.Show(message, "Picarina", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
        internal static T Add<T>(this T parent, params UIElement[] children) where T : Panel {
            foreach (var item in children)
                if (item != null)
                    parent.Children.Add(item);
            return parent;
        }
        internal static StackPanel Col(params UIElement[] elements) => new StackPanel().Add(elements);
        internal static StackPanel Row(params UIElement[] elements) =>
            new StackPanel { Orientation = Orientation.Horizontal }.Add(elements);
        internal static WrapPanel Wrap(params UIElement[] elements) => new WrapPanel().Add(elements);
        internal static DockPanel Dock(UIElement content, UIElement top = null, UIElement bottom = null, UIElement left = null, UIElement right = null) {
            var dock = new DockPanel();
            void Side(UIElement element, Dock side) {
                if (element == null)
                    return;
                DockPanel.SetDock(element, side);
                dock.Children.Add(element);
            }
            Side(top, System.Windows.Controls.Dock.Top);
            Side(bottom, System.Windows.Controls.Dock.Bottom);
            Side(left, System.Windows.Controls.Dock.Left);
            Side(right, System.Windows.Controls.Dock.Right);
            if (content != null)
                dock.Children.Add(content);
            return dock;
        }
        internal static Border Box(UIElement content, string color = "Card", int padding = 10, int radius = 12) =>
            new Border { Child = content, Background = B(color), Padding = new Thickness(padding), CornerRadius = new CornerRadius(radius) };
        internal static ScrollViewer Scroll(UIElement contents) => new ScrollViewer {
            Content = contents,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            CanContentScroll = false
        };
        internal static DockPanel Field(string name, FrameworkElement input) {
            var label = Label(name, 13, "Muted");
            label.MinWidth = 136;
            AutomationProperties.SetName(input, name);
            return Dock(input, left: label);
        }
        [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr hwnd, int key, ref int value, int size);
        internal static void Style(Window w, string title, double width, double height, Window owner = null) {
            var work = SystemParameters.WorkArea;
            w.Title = "Picarina  ·  " + title;
            w.Width = Math.Min(width, work.Width);
            w.Height = Math.Min(height, work.Height);
            w.MinWidth = Math.Min(370, w.Width);
            w.MinHeight = Math.Min(220, w.Height);
            w.Background = B("Base");
            w.Foreground = B("Ink");
            w.UseLayoutRounding = true;
            w.FontFamily = Font;
            w.FontSize = 13;
            if (owner?.IsVisible == true)
                w.Owner = owner;
            w.WindowStartupLocation = w.Owner != null ? WindowStartupLocation.CenterOwner : WindowStartupLocation.CenterScreen;
            w.SourceInitialized += (_, __) => {
                int value = 1;
                DwmSetWindowAttribute(new WindowInteropHelper(w).Handle, 20, ref value, sizeof(int));
            };
        }
        internal static Window Window(string title, double width = 540, double height = 460, Window owner = null) {
            var w = new Window();
            Style(w, title, width, height, owner);
            return w;
        }
        internal static bool Form(Window owner, string title, UIElement body, string verb, Action onAccept = null,
                                  int width = 486, int height = 360) {
            var win = Window(title, width, height, owner);
            var accept = Btn(verb, () => { onAccept?.Invoke(); win.DialogResult = true; }, primary: true);
            accept.IsDefault = true;
            var cancel = Btn("Cancel", win.Close);
            cancel.IsCancel = true;
            var buttons = Row(cancel, accept);
            buttons.HorizontalAlignment = HorizontalAlignment.Right;
            buttons.Margin = new Thickness(0, 10, 0, 0);
            win.Content = Box(Dock(Scroll(body), Label(title, 19, "Ink", true), buttons), "Card", 16, 0);
            return win.ShowDialog() == true;
        }
        internal static string Prompt(Window owner, string title, string initial = "", bool multiline = false, string help = null) {
            var input = Input(initial, multiline: multiline);
            if (multiline) {
                input.MinHeight = 126;
                input.PreviewKeyDown += (_, e) => {
                    if (e.Key == System.Windows.Input.Key.Enter && System.Windows.Input.Keyboard.Modifiers == System.Windows.Input.ModifierKeys.Control) {
                        e.Handled = true;
                        System.Windows.Window.GetWindow(input).DialogResult = true;
                    }
                };
            }
            input.Loaded += (_, __) => { input.Focus(); input.SelectAll(); };
            return Form(owner, title, Col(help != null ? Label(help, 12, "Muted") : null, input), "Apply",
                        height: multiline ? 332 : 230) ? input.Text : null;
        }
        internal const string Images = "Images|*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tiff;*.tif;*.webp;*.ico;*.jxl;*.avif;*.svg;*.heic|All files|*.*";
        internal static string[] OpenMany(Window owner = null, string filter = Images, bool many = true) {
            var dialog = new OpenFileDialog { Filter = filter, Multiselect = many, CheckFileExists = true };
            if (dialog.ShowDialog(owner) != true)
                throw new OperationCanceledException();
            return dialog.FileNames;
        }
        internal static string Open(Window owner = null, string filter = Images) => OpenMany(owner, filter, false)[0];
        internal static string Save(Window owner, string file, string filter, string directory = null, int filterIndex = 1) {
            var dialog = new SaveFileDialog { FileName = file, Filter = filter, FilterIndex = Math.Max(1, filterIndex), AddExtension = true, OverwritePrompt = true };
            if (System.IO.Directory.Exists(directory))
                dialog.InitialDirectory = directory;
            if (dialog.ShowDialog(owner) != true)
                throw new OperationCanceledException();
            return dialog.FileName;
        }
        internal static string Folder(string initial = "") {
            using var dialog = new System.Windows.Forms.FolderBrowserDialog { SelectedPath = initial, ShowNewFolderButton = true };
            if (dialog.ShowDialog() != System.Windows.Forms.DialogResult.OK)
                throw new OperationCanceledException();
            return dialog.SelectedPath;
        }
        internal static void Report(Window owner, string title, string value) {
            var win = Window(title, 660, 498, owner);
            var text = Input(value, multiline: true);
            text.IsReadOnly = true;
            var buttons = Wrap(Btn("Copy", () => ClipboardAccess.SetText(text.Text), "copy", true),
                               Btn("Save text", () => File.WriteAllText(Save(win, title + ".txt", "Text|*.txt"), text.Text), "save_2"),
                               Btn("Close", win.Close));
            win.Content = Box(Dock(text, Label(title, 18, "Ink", true), buttons), "Card", 12, 0);
            win.ShowDialog();
        }
    }
}
