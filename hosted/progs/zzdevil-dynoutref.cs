using System;

// Devil: dynamic call with out/ref arguments through the binder.
class P {
    static void Bump(ref int x) { x++; }
    static bool Parse(string s, out int v) { return int.TryParse(s, out v); }
    static void Main() {
        dynamic d = new P2();
        int v = 1;
        d.Bump(ref v);
        Console.WriteLine(v);
        int w;
        bool ok = d.Parse("123", out w);
        Console.WriteLine(ok);
        Console.WriteLine(w);
        dynamic n = null;
        int z;
        try { int.TryParse(n, out z); Console.WriteLine("parsed-null"); }
        catch (Exception) { Console.WriteLine("threw"); }
    }
}
class P2 {
    public void Bump(ref int x) { x += 10; }
    public bool Parse(string s, out int v) { return int.TryParse(s, out v); }
}
