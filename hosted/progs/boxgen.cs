using System;

interface IShape { string Describe(); int Area(); }

struct Sq : IShape
{
    public int Side;
    public Sq(int s) { Side = s; }
    public string Describe() { return "square " + Side; }
    public int Area() { return Side * Side; }
}

struct Pair : IShape
{
    public int A, B, C;
    public Pair(int a, int b, int c) { A = a; B = b; C = c; }
    public string Describe() { return "pair " + A + "," + B + "," + C; }
    public int Area() { return A + B + C; }
}

class Program
{
    // `constrained. !!T callvirt` over a struct with several fields: the receiver is a
    // managed pointer to the value, and the method reads its fields through it.
    static string Ask<T>(T x) where T : IShape { return x.Describe() + " / " + x.Area(); }

    // A generic method over a struct with NO constraint also has to lay it out exactly.
    static T Pick<T>(T a, T b, bool second) { return second ? b : a; }

    static void Main()
    {
        Console.WriteLine(Ask(new Sq(3)));
        Console.WriteLine(Ask(new Pair(1, 2, 3)));
        IShape s = new Sq(4);
        Console.WriteLine(s.Describe());
        Console.WriteLine(s.Area());
        Console.WriteLine(Pick(new Pair(7, 8, 9), new Pair(4, 5, 6), false).Area());
        Console.WriteLine(Pick(new Pair(7, 8, 9), new Pair(4, 5, 6), true).Area());
        Pair p = Pick(new Pair(1, 1, 1), new Pair(2, 2, 2), true);
        Console.WriteLine(p.A + p.B + p.C);
    }
}
