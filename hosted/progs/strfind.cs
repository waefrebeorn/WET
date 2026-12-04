using System;

class T {
    static void Show(string label, Func<object> f) {
        try { Console.WriteLine(label + "=" + f()); }
        catch (Exception e) { Console.WriteLine(label + " threw " + e.GetType().Name); }
    }
    static void Main() {
        string s = "abc.def.ghi";
        Show("d1", () => s.IndexOf('.'));
        Show("d2", () => s.IndexOf('.', 4));
        Show("d3", () => s.IndexOf('.', 1, 3));
        Show("d4", () => s.IndexOf("def"));
        Show("d5", () => s.IndexOf("DEF", StringComparison.Ordinal));
        Show("d6", () => s.IndexOf("DEF", StringComparison.OrdinalIgnoreCase));
        Show("d7", () => s.IndexOf('.', 20));
        Show("d8", () => s.IndexOf('.', 1, 100));
        Show("d9", () => s.IndexOf('g', 4, 2));
        Show("d10", () => s.IndexOf("", 5));
        Show("d12", () => "ABC".IndexOf("b", StringComparison.OrdinalIgnoreCase));
    }
}