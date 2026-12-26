using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Picarina.Studio {
    sealed class EffectStep {
        public string Name;
        public int Amount;
        public override string ToString() => Name + "    " + Amount;
    }
    sealed class Recipe {
        public string Name = "";
        public List<EffectStep> Steps = new List<EffectStep>();
        public BitmapSource Apply(BitmapSource image) {
            foreach (var step in Steps) {
                switch (step.Name) {
                    case "Fit longest side":
                        image = Raster.Fit(image, UI.Clamp(step.Amount, 1, 16384));
                        break;
                    case "Rotate clockwise":
                        image = Raster.Rotate(image, 90);
                        break;
                    case "Rotate counterclockwise":
                        image = Raster.Rotate(image, -90);
                        break;
                    case "Flip horizontally":
                        image = Raster.Flip(image, true);
                        break;
                    case "Flip vertically":
                        image = Raster.Flip(image, false);
                        break;
                    case "White padding":
                        image = Renderer.Frame(image, new Backdrop {
                            Mode = 2,
                            Padding = UI.Clamp(step.Amount, 0, 3000),
                            Radius = 0,
                            Shadow = 0,
                            Start = "#FFFFFF"
                        });
                        break;
                    case "Round corners":
                        image = Renderer.Frame(image, new Backdrop {
                            Mode = 1,
                            Padding = 0,
                            Radius = UI.Clamp(step.Amount, 0, 3000),
                            Shadow = 0
                        });
                        break;
                    default:
                        image = Filters.Apply(image, step.Name, step.Amount);
                        break;
                }
            }
            return image;
        }
    }

    static class EffectPresets {
        static readonly string[] Steps = Filters.Names.Skip(1).Concat(new[]{
            "Fit longest side","White padding","Round corners","Rotate clockwise","Rotate counterclockwise",
            "Flip horizontally","Flip vertically"}).ToArray();

        internal static Recipe Choose(Window owner, Settings prefs, BitmapSource source) {
            var win = UI.Window("Image effects presets", 804, 698, owner);
            var recipes = Store.Json().Deserialize<List<Recipe>>(Store.Json().Serialize(prefs.Recipes));
            var name = UI.Input("");
            var pick = UI.Choice(new[] { "New preset" });
            var step = UI.Choice(Steps, 0, 175);
            var strength = UI.Input("20", 64);
            var list = new ListBox {
                Height = 180,
                Margin = new Thickness(3),
                Background = UI.B("Panel"),
                Foreground = UI.B("Ink"),
                BorderBrush = UI.B("Rim")
            };
            var preview = new Image { Height = 236, Stretch = Stretch.Uniform };
            var original = Raster.Fit(source, 430);
            var status = UI.Label("", 12, "Muted");
            var draft = new Recipe();
            Recipe result = null;
            void Refresh(int index = -1) {
                list.ItemsSource = null;
                list.ItemsSource = draft.Steps;
                list.SelectedIndex = index;
                try {
                    var sample = Store.Json().Deserialize<Recipe>(Store.Json().Serialize(draft));
                    double factor = 1;
                    foreach (var operation in sample.Steps) {
                        if (operation.Name == "White padding" || operation.Name == "Round corners" || operation.Name == "Fit longest side")
                            operation.Amount = (int)Math.Round(operation.Amount * factor * original.PixelWidth / source.PixelWidth);
                    }
                    preview.Source = sample.Apply(original);
                    status.Text = draft.Steps.Count == 0 ? "Add an effect to the chain." : "Preview at reduced scale";
                } catch (Exception ex) { status.Text = ex.Message; preview.Source = null; }
            }
            void Load() {
                int i = pick.SelectedIndex - 1;
                draft = i < 0 ? new Recipe() : Store.Json().Deserialize<Recipe>(Store.Json().Serialize(recipes[i]));
                name.Text = draft.Name;
                Refresh();
            }
            void Choices(int index) {
                pick.ItemsSource = new[] { "New preset" }.Concat(recipes.Select(r => r.Name)).ToArray();
                pick.SelectedIndex = UI.Clamp(index, 0, recipes.Count);
            }
            Choices(recipes.Count == 0 ? 0 : 1);
            pick.SelectionChanged += (_, __) => Load();
            Load();
            void Add() {
                if (draft.Steps.Count >= 32)
                    throw new InvalidOperationException("Use up to 32 effects in a preset.");
                string op = (string)step.SelectedItem;
                int value = op == "Fit longest side" ? UI.Number(strength, 1, 16384) :
                    op == "White padding" || op == "Round corners" ? UI.Number(strength, 0, 3000) : UI.Number(strength, -100, 100);
                draft.Steps.Add(new EffectStep { Name = op, Amount = value });
                Refresh(draft.Steps.Count - 1);
            }
            void Move(int by) {
                int i = list.SelectedIndex, j = i + by;
                if (i < 0 || j < 0 || j >= draft.Steps.Count)
                    return;
                (draft.Steps[i], draft.Steps[j]) = (draft.Steps[j], draft.Steps[i]);
                Refresh(j);
            }
            void Save() {
                if (draft.Steps.Count == 0 || string.IsNullOrWhiteSpace(name.Text))
                    throw new ArgumentException("Name a non-empty preset first.");
                int i = recipes.FindIndex(r => r.Name == name.Text.Trim());
                draft.Name = name.Text.Trim();
                var copy = Store.Json().Deserialize<Recipe>(Store.Json().Serialize(draft));
                if (i >= 0)
                    recipes[i] = copy;
                else { i = recipes.Count; recipes.Add(copy); }
                prefs.Recipes = recipes;
                prefs.Save();
                Choices(i + 1);
                status.Text = "Preset saved.";
            }
            void Delete() {
                int i = pick.SelectedIndex - 1;
                if (i < 0 || MessageBox.Show(win, "Remove this effect preset?", "Picarina", MessageBoxButton.YesNo) != MessageBoxResult.Yes)
                    return;
                foreach (var f in prefs.Flows)
                    if (f.Recipe == recipes[i].Name)
                        f.Recipe = "";
                recipes.RemoveAt(i);
                prefs.Recipes = recipes;
                prefs.Save();
                Choices(0);
            }
            var panel = UI.Col(UI.Label("Image effects", 20, "Ink", true), UI.Field("Preset", pick), UI.Field("Name", name),
                UI.Wrap(UI.Btn("Save preset", Save, "save_2"), UI.Btn("Remove preset", Delete, "delete")),
                UI.Heading("Apply from top to bottom"),
                UI.Wrap(step, strength, UI.Btn("Add", Add, "add")), list, UI.Wrap(
                    UI.Btn("Up", () => Move(-1), "arrow_up"), UI.Btn("Down", () => Move(1), "arrow_down"),
                    UI.Btn("Remove", () => { int i = list.SelectedIndex; if (i >= 0) { draft.Steps.RemoveAt(i); Refresh(); } }, "delete")));
            var right = UI.Col(preview, status);
            right.Width = 315;
            var cancel = UI.Btn("Cancel", win.Close);
            cancel.IsCancel = true;
            var controls = UI.Wrap(cancel, UI.Btn("Apply effects", () => {
                if (draft.Steps.Count == 0 || preview.Source == null)
                    throw new InvalidOperationException("Add at least one valid effect.");
                result = draft;
                win.DialogResult = true;
            }, "check", true));
            controls.HorizontalAlignment = HorizontalAlignment.Right;
            win.Content = UI.Box(UI.Dock(UI.Scroll(panel), right: right, bottom: controls), "Card", 16, 0);
            win.ShowDialog();
            return result;
        }

        internal static void Batch(Settings prefs) {
            var files = UI.OpenMany();
            var first = Raster.Load(files[0]);
            var recipe = Choose(null, prefs, first);
            if (recipe == null)
                return;
            if (files.Length == 1) { Workspace.Edit(prefs, new Document(recipe.Apply(first))); return; }
            var dir = UI.Folder(Path.GetDirectoryName(files[0]));
            var messages = new List<string>();
            foreach (var path in files) {
                try {
                    var image = recipe.Apply(Raster.Load(path));
                    string dest = Store.Unique(dir, Path.GetFileNameWithoutExtension(path) + "-processed", "." + prefs.Format,
                        Raster.Encode(image, "." + prefs.Format, prefs.Quality));
                    messages.Add(dest);
                } catch (Exception e) { messages.Add("Skipped " + path + "   " + e.Message); }
            }
            UI.Report(null, "Processed images", string.Join(Environment.NewLine, messages));
        }
    }
}
