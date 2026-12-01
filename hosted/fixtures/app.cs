using System;

// A whole program, not a probe: the point is to run it twice -- once by the CLR, once by the
// interpreter -- and compare stdout byte for byte. Every construct here is one the interpreter
// claims to support, so a difference is a real defect rather than an unsupported feature
// being noticed for the first time.
struct Point
{
    public int X;
    public int Y;
    public Point(int x, int y) { X = x; Y = y; }
    public int Sum { get { return X + Y; } }
}

abstract class Shape
{
    public abstract int Area();
    public virtual string Name() { return "shape"; }
}

class Square : Shape
{
    int side;
    public Square(int s) { side = s; }
    public override int Area() { return side * side; }
    public override string Name() { return "square"; }
}

interface ICounted
{
    int Count();
}

class Tally : ICounted
{
    static int made;
    int n;
    public Tally() { n = ++made; }
    public int Count() { return n; }
    public static int Made() { return made; }
}

class Boxed
{
    public int Value;
    public Boxed(int v) { Value = v; }
    public override string ToString() { return "box(" + Value.ToString() + ")"; }
}

// a type initialiser: the CLR runs .cctor before the first static access, and a field it has
// not assigned yet reads as its TYPE's zero (int 0), never as "nothing"
static class Counter2
{
    static int seeded = 41;
    static int unset;
    static Counter2() { seeded = seeded + 1; }
    public static int Seeded() { return seeded; }
    public static int Unset() { return unset; }
}

static class Program
{
    static int Fib(int n)
    {
        int a = 0, b = 1;
        for (int i = 0; i < n; i++) { int t = a + b; a = b; b = t; }
        return a;
    }

    static int Fact(int n) { return n <= 1 ? 1 : n * Fact(n - 1); }

    static void Swap<T>(ref T a, ref T b)
    {
        T t = a; a = b; b = t;
    }

    static string Describe(int n)
    {
        switch (n % 3)
        {
            case 0: return "three";
            case 1: return "one";
            default: return "two";
        }
    }

    static int SafeDivide(int a, int b)
    {
        try { return a / b; }
        catch (DivideByZeroException) { return -1; }
    }

    static int SafeSub(string s, int at)
    {
        try { return s.Substring(at).Length; }
        catch (ArgumentOutOfRangeException) { return -1; }
    }

    static int Index(string s, int at)
    {
        try { return s[at]; }
        catch (IndexOutOfRangeException) { return -1; }
    }

    static void Main()
    {
        Console.WriteLine("fib(20)=" + Fib(20).ToString());
        Console.WriteLine("fact(6)=" + Fact(6).ToString());

        int[] a = new int[5];
        for (int i = 0; i < a.Length; i++) a[i] = i * i;
        int sum = 0;
        for (int i = 0; i < a.Length; i++) sum += a[i];
        Console.WriteLine("sum=" + sum.ToString());

        Point p = new Point(3, 4);
        Console.WriteLine("point=" + p.Sum.ToString());

        int x = 1, y = 2;
        Swap<int>(ref x, ref y);
        Console.WriteLine("swapped=" + x.ToString() + "," + y.ToString());

        Console.WriteLine("divide=" + SafeDivide(10, 0).ToString());
        Console.WriteLine("divide=" + SafeDivide(10, 2).ToString());

        for (int i = 0; i < 4; i++) Console.WriteLine(Describe(i));

        // virtual dispatch through a base-class reference
        Shape s = new Square(5);
        Console.WriteLine("area=" + s.Area().ToString() + " name=" + s.Name());

        // an interface call through an interface reference
        ICounted c1 = new Tally();
        ICounted c2 = new Tally();
        Console.WriteLine("counts=" + c1.Count().ToString() + "," + c2.Count().ToString()
                          + " made=" + Tally.Made().ToString());

        // a reference type's own ToString override, called directly
        Boxed bx = new Boxed(9);
        Console.WriteLine("boxed=" + bx.ToString() + " value=" + bx.Value.ToString());

        // a bounds failure the runtime raises itself, caught and recovered from
        string word = "abcdef";
        Console.WriteLine("index=" + Index(word, 2).ToString());
        Console.WriteLine("index=" + Index(word, 40).ToString());

        // the type initialiser runs once, and an unassigned static reads as 0
        Console.WriteLine("seeded=" + Counter2.Seeded().ToString());
        Console.WriteLine("unset=" + Counter2.Unset().ToString());
        Console.WriteLine("seeded again=" + Counter2.Seeded().ToString());

        // ordinal string operations: every one of these is a code-unit comparison, so the
        // answer cannot depend on a culture the interpreter does not have
        string phrase = "  Hello, World  ";
        string t = phrase.Trim();
        Console.WriteLine("trim=" + t.Length.ToString() + " idx=" + t.IndexOf('o').ToString()
                          + " upper=" + t.ToUpper()
                          + " has=" + t.Contains("World").ToString()
                          + " starts=" + t.StartsWith("Hello").ToString()
                          + " ends=" + t.EndsWith("World").ToString()
                          + " cmp=" + t.CompareTo("Hello, World").ToString());
        // and an out-of-range argument must be CATCHABLE, not fatal
        Console.WriteLine("sub=" + SafeSub("abcdef", 10).ToString()
                          + "," + SafeSub("abcdef", 2).ToString());

        // cross-image execution: Math.Abs/Max/Min are mscorlib methods with real IL bodies, so
        // these run image 1's instructions on image 0's stack
        Console.WriteLine("abs=" + Math.Abs(-7).ToString() + " max=" + Math.Max(3, 9).ToString()
                          + " min=" + Math.Min(-2, 5).ToString());

        /* String.Format runs mscorlib's FormatHelper into a StringBuilder, which this
         * interpreter cannot lay out -- the call used to LOOP there. The grammar is
         * implemented directly (see the intrinsic table), so these are the CLR's answers. */
        Console.WriteLine(string.Format("fmt={0}-{1}-{2}", 1, "two", 3.5));
        Console.WriteLine(string.Format("{{esc}} {0}", true));

        double d = 1.0 / 3.0;
        Console.WriteLine("third=" + d.ToString());
        // the overloads whose arguments share one ILV_I4 slot: bool and char must print as
        // True/False and as a character, not as 1 and 88
        Console.WriteLine(true);
        Console.WriteLine(false);
        Console.WriteLine('x');
        Console.WriteLine(12345);
        Console.WriteLine(2.5);
        Console.Write("no");
        Console.Write("newline");
        Console.WriteLine();
        Console.WriteLine("done");
    }
}
