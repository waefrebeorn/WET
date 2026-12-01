using System;

enum Color { Red, Green = 5, Blue }
[Flags] enum Perm { None = 0, Read = 1, Write = 2, Exec = 4, All = 7 }

class Program {
    static void Main() {
        Color c = Color.Green;
        Console.WriteLine("name=" + c.ToString());
        Console.WriteLine("val=" + ((int)c).ToString());
        Console.WriteLine("blue=" + ((int)Color.Blue).ToString());
        Console.WriteLine("fmt=" + c.ToString("D") + "/" + ((Color)5).ToString());

        Perm p = Perm.Read | Perm.Exec;
        Console.WriteLine("flags=" + p.ToString());
        Console.WriteLine("has=" + ((p & Perm.Exec) == Perm.Exec).ToString());
        Console.WriteLine("all=" + ((Perm)7).ToString());
        Console.WriteLine("none=" + Perm.None.ToString());

        object boxed = Color.Blue;
        Console.WriteLine("boxed=" + boxed.ToString() + " type=" + (boxed is Color).ToString());
        Console.WriteLine("eq=" + (boxed.Equals(Color.Blue)).ToString());
        Console.WriteLine("hash=" + (Color.Red.GetHashCode()).ToString());

        Color[] cs = { Color.Blue, Color.Red, Color.Green };
        Array.Sort(cs);
        string s = "";
        for (int i = 0; i < cs.Length; i++) s += cs[i].ToString() + ",";
        Console.WriteLine("sorted=" + s);

        Console.WriteLine("cmp=" + c.CompareTo(Color.Blue).ToString());
        Console.WriteLine("switch=" + Describe(c));
    }

    static string Describe(Color c) {
        switch (c) {
            case Color.Red: return "r";
            case Color.Green: return "g";
            default: return "?";
        }
    }
}
