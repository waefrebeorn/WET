using System;

class Program
{
    static int Sum(params int[] xs)
    {
        int t = 0;
        foreach (int x in xs) t += x;
        return t;
    }

    static void Swap(ref int a, ref int b)
    {
        int t = a;
        a = b;
        b = t;
    }

    static bool TryDiv(int a, int b, out int q)
    {
        if (b == 0) { q = 0; return false; }
        q = a / b;
        return true;
    }

    static int WithDefaults(int a, int b = 10, int c = 100) { return a + b + c; }

    static int Count(int[] xs)
    {
        int n = 0;
        foreach (int x in xs) n++;
        return n;
    }

    static void Main()
    {
        Console.WriteLine(Sum(1, 2, 3).ToString());
        Console.WriteLine(Sum().ToString());
        Console.WriteLine(Sum(new int[] { 4, 5 }).ToString());

        int a = 1, b = 2;
        Swap(ref a, ref b);
        Console.WriteLine(a + "," + b);

        int q;
        Console.WriteLine(TryDiv(9, 3, out q).ToString() + ":" + q);
        Console.WriteLine(TryDiv(9, 0, out q).ToString() + ":" + q);

        Console.WriteLine(WithDefaults(1).ToString());
        Console.WriteLine(WithDefaults(1, 2).ToString());
        Console.WriteLine(WithDefaults(1, c: 3).ToString());

        Console.WriteLine(Count(new int[0]).ToString() + Count(new int[7]).ToString());

        int[] grid = new int[5];
        for (int i = 0; i < grid.Length; i++) grid[i] = i * i;
        int acc = 0;
        foreach (int v in grid) acc += v;
        Console.WriteLine("acc=" + acc);
    }
}
