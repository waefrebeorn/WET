// A boxed primitive is its VALUE, and a generic method over a primitive runs the primitive's own
// method -- `object o = 5; o.GetHashCode()` is Int32::GetHashCode, and `GH<int>(7)` is the same
// call through `constrained. !!T`. This program exists because the interpreter once answered
// GetHashCode on a box from the STRING branch of callvirt (a box carries no TypeDef row), which is
// a wrong number rather than a refusal: no gate could see it until a program asked.
using System;
using System.Collections.Generic;

class Program
{
    static int GH<T>(T v) { return v.GetHashCode(); }
    static string TS<T>(T v) { return v.ToString(); }
    static bool EQ<T>(T a, T b) { return a.Equals(b); }
    static int CMP<T>(T a, T b) where T : IComparable<T> { return a.CompareTo(b); }

    static void Main()
    {
        object o = 5;
        Console.WriteLine("hash=" + o.GetHashCode().ToString());
        Console.WriteLine("str=" + o.ToString());
        Console.WriteLine("eq=" + EQ(3, 3).ToString() + "/" + EQ(3, 4).ToString());

        Console.WriteLine("i8=" + GH(4294967297L).ToString() + " " + TS(4294967297L));
        Console.WriteLine("i4=" + GH(-7).ToString() + " " + TS(-7));
        Console.WriteLine("bool=" + TS(true) + " " + GH(true).ToString() + " " + GH(false).ToString());
        Console.WriteLine("char=" + TS('A') + " " + GH('A').ToString());
        Console.WriteLine("r8=" + TS(2.5) + " " + GH(2.5).ToString() + " " + GH(0.0).ToString());
        Console.WriteLine("r4=" + TS(1.5f) + " " + GH(1.5f).ToString());
        Console.WriteLine("cmp=" + CMP(3, 9).ToString() + "/" + CMP(9, 3).ToString() + "/" + CMP(4, 4).ToString());

        // A Box<T> field holds !0, so the constrained call reads the instantiation of the TYPE.
        var bi = new Box<int>(42);
        var bl = new Box<long>(7L);
        Console.WriteLine("box=" + bi.Get().ToString() + " " + bi.Hash().ToString() + " " +
                          bl.Get().ToString() + " " + bl.Hash().ToString());

        var ints = new List<int> { 5, 3, 9, 1 };
        ints.Sort();
        Console.Write("sorted=");
        for (int i = 0; i < ints.Count; i++)
        {
            if (i > 0) Console.Write(",");
            Console.Write(ints[i]);
        }
        Console.WriteLine();

        var d = new Dictionary<string, int>();
        d["alpha"] = 1; d["bravo"] = 2;
        Console.WriteLine("dict=" + d["alpha"].ToString() + d["bravo"].ToString() + d.Count.ToString());
    }
}

// The field's type is the type parameter, so `constrained. !0` here has no object to ask: only the
// instantiation in flight says what kind of value the cell holds.
class Box<T>
{
    T v;
    public Box(T value) { v = value; }
    public T Get() { return v; }
    public int Hash() { return v.GetHashCode(); }
}
