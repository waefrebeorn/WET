using System;
class Program {
    static void Main() {
        int[] a = new int[5];
        for (int i = 0; i < a.Length; i++) a[i] = i * i;
        int s = 0;
        foreach (int x in a) s += x;
        Console.WriteLine("len=" + a.Length.ToString() + " sum=" + s.ToString());
        int[] e = new int[0];
        Console.WriteLine("empty=" + e.Length.ToString());
        int[,] m = new int[2, 3];
        Console.WriteLine("rank=" + m.Rank.ToString() + " dim0=" + m.GetLength(0).ToString()
                          + " dim1=" + m.GetLength(1).ToString());
        m[1, 2] = 7;
        Console.WriteLine("cell=" + m[1, 2].ToString());
        string[] names = { "a", "bb", "ccc" };
        Console.WriteLine("n=" + names.Length.ToString() + " last=" + names[2]);
    }
}
