using System;

struct Pt { public int X, Y; public Pt(int x, int y) { X = x; Y = y; }
            public override string ToString() { return "(" + X + "," + Y + ")"; } }

class Program {
    static void Main() {
        int? a = 5;
        int? b = null;
        Console.WriteLine("1 " + a.HasValue.ToString() + a.GetValueOrDefault().ToString());
        Console.WriteLine("2 " + b.HasValue.ToString() + b.GetValueOrDefault(-1).ToString());
        Console.WriteLine("3 " + (a ?? 9).ToString() + (b ?? 9).ToString());
        Console.WriteLine("4 " + a.ToString() + "/" + (b.HasValue ? "y" : "n"));

        object o = a;                       /* box a T? with a value: boxes the VALUE, not the nullable */
        object n = b;                       /* box a T? with no value: null reference */
        Console.WriteLine("5 " + o.ToString() + "/" + (n == null).ToString());
        Console.WriteLine("6 " + (o is int).ToString() + "/" + (n is int).ToString());

        int? sum = a + b;                   /* lifted arithmetic: null absorbs */
        int? sum2 = a + 3;
        Console.WriteLine("7 " + (sum.HasValue ? "y" : "n") + sum2.ToString());

        Pt? p = new Pt(1, 2);
        Pt? q = null;
        Console.WriteLine("8 " + p.Value.ToString() + "/" + (q.HasValue ? "y" : "n"));
        if (p.HasValue) Console.WriteLine("9 " + p.Value.X.ToString() + p.Value.Y.ToString());

        Console.WriteLine("c " + a.Value.CompareTo(3).ToString() + "/" + a.Equals(5).ToString() + "/" + b.Equals(null).ToString());
        Console.WriteLine("h " + a.GetHashCode().ToString());

        int?[] arr = { 1, null, 3 };
        int total = 0;
        for (int i = 0; i < arr.Length; i++) if (arr[i].HasValue) total += arr[i].GetValueOrDefault();
        Console.WriteLine("a " + total.ToString());
    }
}
