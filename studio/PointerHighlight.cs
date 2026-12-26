using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Threading;

namespace Picarina.Studio {
    sealed class PointerOptions {
        public bool Halo = true, Left = true, Right = true, Middle = true, Ripple = true, Crosshair = false;
        public int Radius = 24, Duration = 460, Opacity = 42;
        public string Normal = "#FFCA55", Primary = "#FF7158", Secondary = "#82ACFF", Auxiliary = "#4EE6BD";
    }

    // A small click-through window follows the halo. Ripples own their original
    // screen position and expire independently when the pointer moves away.
    static class PointerHighlight {
        sealed class Ring : FrameworkElement {
            internal Brush Color;
            internal double Radius, Progress;
            internal bool Crosshair, Pulse;
            protected override void OnRender(DrawingContext dc) {
                var center = new Point(ActualWidth / 2, ActualHeight / 2);
                double r = Pulse ? Radius * (1 + .95 * Progress) : Radius;
                var pen = new Pen(Color, 2);
                dc.DrawEllipse(Pulse ? null : Color, pen, center, r, r);
                if (Crosshair) {
                    dc.DrawLine(pen, center - new Vector(r + 8, 0), center + new Vector(r + 8, 0));
                    dc.DrawLine(pen, center - new Vector(0, r + 8), center + new Vector(0, r + 8));
                }
            }
        }
        sealed class View {
            internal Window Window;
            internal Ring Ring;
            internal IntPtr Handle;
            internal long Started;
            internal void Move(System.Drawing.Point point) {
                int radius = (int)(Window.Width * VisualTreeHelper.GetDpi(Window).DpiScaleX / 2);
                Native.SetWindowPos(Handle, IntPtr.Zero, point.X - radius, point.Y - radius, 0, 0, 0x15);
            }
        }
        static View Overlay(PointerOptions prefs) {
            int radius = UI.Clamp(prefs.Radius, 8, 72);
            var view = new View { Ring = new Ring { Radius = radius, Color = Brushes.Transparent } };
            var w = view.Window = UI.Window("Pointer highlight");
            w.MinWidth = w.MinHeight = 0;
            w.Width = w.Height = radius * 4 + 24;
            w.WindowStyle = WindowStyle.None;
            w.ResizeMode = ResizeMode.NoResize;
            w.Topmost = true;
            w.ShowActivated = false;
            w.ShowInTaskbar = false;
            w.AllowsTransparency = true;
            w.Background = Brushes.Transparent;
            w.IsHitTestVisible = false;
            w.Content = view.Ring;
            w.SourceInitialized += (_, __) => {
                view.Handle = new WindowInteropHelper(w).Handle;
                Native.SetStyle(view.Handle, -20, new IntPtr(Native.GetStyle(view.Handle, -20).ToInt64() | 0x080000A0L));
            };
            w.Show();
            return view;
        }
        internal static void Toggle(PointerOptions prefs) => Begin(prefs, true);

        // A recording borrows an existing highlighter. Only close an overlay
        // created by this particular segment, never a standalone session.
        internal static Action Begin(PointerOptions prefs, bool toggle) {
            var quit = new EventWaitHandle(false, EventResetMode.AutoReset, @"Local\Picarina.PointerHighlight", out bool created);
            if (!created) { if (toggle) quit.Set(); quit.Dispose(); return null; }
            var halo = Overlay(prefs);
            var pulses = new List<View>();
            var clock = Stopwatch.StartNew();
            var timer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(16) };
            var colors = new[] { UI.BrushOf(prefs.Primary), UI.BrushOf(prefs.Secondary), UI.BrushOf(prefs.Auxiliary) };
            var normal = UI.BrushOf(prefs.Normal);
            var keys = new[] { 1, 2, 4 };
            var enabled = new[] { prefs.Left, prefs.Right, prefs.Middle };
            var down = new bool[3];
            double opacity = UI.Clamp(prefs.Opacity, 5, 100) / 100.0;
            void Tick() {
                if (quit.WaitOne(0)) { halo.Window.Close(); return; }
                var p = System.Windows.Forms.Cursor.Position;
                halo.Move(p);
                Brush current = prefs.Halo ? normal : null;
                for (int i = 0; i < 3; ++i) {
                    if (!enabled[i])
                        continue;
                    bool pressed = Native.GetAsyncKeyState(keys[i]) < 0;
                    if (pressed)
                        current = colors[i];
                    if (down[i] != pressed && (pressed && prefs.Ripple || !pressed && prefs.Crosshair)) {
                        var pulse = pulses.FirstOrDefault(v => v.Window.Opacity == 0);
                        if (pulse == null && pulses.Count < 6) { pulse = Overlay(prefs); pulses.Add(pulse); }
                        if (pulse != null) {
                            pulse.Move(p);
                            pulse.Started = clock.ElapsedMilliseconds;
                            pulse.Ring.Pulse = true;
                            pulse.Ring.Crosshair = !pressed;
                            pulse.Ring.Color = colors[i];
                            pulse.Window.Opacity = 1;
                        }
                    }
                    down[i] = pressed;
                }
                if (current != halo.Ring.Color) {
                    halo.Window.Opacity = current == null ? 0 : opacity;
                    halo.Ring.Color = current;
                    halo.Ring.InvalidateVisual();
                }
                foreach (var ring in pulses) {
                    if (ring.Window.Opacity == 0)
                        continue;
                    ring.Ring.Progress = UI.Clamp((clock.ElapsedMilliseconds - ring.Started) / (double)Math.Max(1, prefs.Duration), 0, 1);
                    ring.Window.Opacity = 1 - ring.Ring.Progress;
                    ring.Ring.InvalidateVisual();
                }
            }
            timer.Tick += (_, __) => Tick();
            halo.Window.Closed += (_, __) => { timer.Stop(); foreach (var ring in pulses) ring.Window.Close(); quit.Dispose(); };
            Tick();
            timer.Start();
            return () => { if (halo.Window.IsVisible) halo.Window.Close(); };
        }
    }
}
