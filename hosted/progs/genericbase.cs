using System;

// A field of a GENERIC base occupies a slot before the derived type's own fields. This is the one
// bug class that produces a SILENT WRONG VALUE rather than a refusal: with the base counted as
// zero slots, `x.a` read the slot of `x.c` and `x.b` read a delegate pointer. Measured against the
// desktop CLR, which is the only thing that can tell the two layouts apart.
class Base<T>
{
    public T a;
    public int b;
}

class Derived : Base<string>
{
    public int c;
    public Func<int, int> d;
}

class Program
{
    static void Main()
    {
        var x = new Derived();
        x.a = "s"; x.b = 2; x.c = 3; x.d = v => v + 1;
        Console.WriteLine("f=[" + x.a + "|" + x.b + "|" + x.c + "|" + x.d(1) + "]");

        var y = new Derived();
        y.a = "t"; y.b = 9; y.c = 8;
        Console.WriteLine("g=[" + y.a + "|" + y.b + "|" + y.c + "|" + (y.d == null) + "]");

        // The base is reached through its own name, so the same slots are written and read again.
        Base<string> p = x;
        p.a = "u";
        p.b = p.b + 1;
        Console.WriteLine("h=[" + x.a + "|" + x.b + "|" + p.a + "|" + p.b + "]");
    }
}
