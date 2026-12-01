/* objmodel.cs -- the fixture assembly for the interpreter's object model.
 *
 * A FIXTURE rather than a mscorlib method, because both runtimes then execute the same IL
 * and the expected values are whatever the CLR prints for the same calls.
 *
 * Every probe stays inside THIS assembly on purpose. A fixture that used List<int> or
 * StringBuilder would need the BCL: those tokens are MemberRefs whose parent is a
 * TypeRef/TypeSpec, i.e. a second assembly, and this interpreter loads one image (that
 * boundary is asserted separately, in the test, rather than hidden).
 *
 * Built by the Makefile's `fixture` target with the .NET Framework's csc.exe (C# 5).
 */
using System.Collections.Generic;

public class Point
{
    public int X;
    public int Y;

    public Point(int x, int y) { X = x; Y = y; }
    public int Sum() { return X + Y; }
    public virtual int Scale(int k) { return Sum() * k; }
}

public class Point3 : Point
{
    public int Z;

    public Point3(int x, int y, int z) : base(x, y) { Z = z; }
    public override int Scale(int k) { return (Sum() + Z) * k; }
}

public static class Counter
{
    public static int Value;
    public static void Reset() { Value = 0; }
    public static void Bump() { Value = Value + 1; }
}

/* an instance field that holds an array, written the way StringBuilder does it */
public class CharBag
{
    private char[] _c;
    private int _n;

    public CharBag(int cap) { _c = new char[cap]; }
    public int Length { get { return _n; } }

    public void Add(char c)
    {
        if (_n < _c.Length) { _c[_n] = c; _n = _n + 1; }
    }
}

/* a reference field pointing at the same type: traversal, not just access */
public class Node
{
    public int V;
    public Node Next;

    public Node(int v) { V = v; }
}

/* a growable array: allocation, element copy, field reassignment */
public class IntBag
{
    private int[] _a;
    private int _n;

    public IntBag(int cap) { _a = new int[cap]; }

    public void Add(int v)
    {
        if (_n == _a.Length)
        {
            int[] b = new int[_a.Length * 2];
            for (int i = 0; i < _a.Length; i++) b[i] = _a[i];
            _a = b;
        }
        _a[_n] = v;
        _n = _n + 1;
    }

    public int Sum()
    {
        int s = 0;
        for (int i = 0; i < _n; i++) s += _a[i];
        return s;
    }
}

public static class Probes
{
    /* newobj + a non-virtual instance call */
    public static int ObjectProbe()
    {
        Point p = new Point(3, 4);
        return p.Sum();
    }

    /* stfld / ldfld on a reference type */
    public static int FieldProbe()
    {
        Point p = new Point(3, 4);
        p.X = 10;
        return p.X + p.Y;
    }

    /* callvirt resolving to the derived override */
    public static int VirtualProbe()
    {
        Point p = new Point3(1, 2, 3);
        return p.Scale(2);
    }

    /* ldsfld / stsfld */
    public static int StaticProbe()
    {
        Counter.Reset();
        Counter.Bump();
        Counter.Bump();
        Counter.Bump();
        return Counter.Value;
    }

    /* newarr / ldlen / stelem.i4 / ldelem.i4 */
    public static int ArrayProbe()
    {
        int[] a = new int[5];
        for (int i = 0; i < a.Length; i++) a[i] = i * i;
        int s = 0;
        for (int i = 0; i < a.Length; i++) s += a[i];
        return s;
    }

    /* a char[] field, a property and a guard: the StringBuilder shape, no BCL */
    public static int ChunkProbe()
    {
        CharBag b = new CharBag(8);
        b.Add('x');
        b.Add('y');
        b.Add('z');
        b.Add('w');
        b.Add('v');
        return b.Length * 10 + (int)'z';
    }

    /* a self-referential field: build a chain of five nodes and walk it */
    public static int NodeProbe()
    {
        Node head = new Node(1);
        head.Next = new Node(2);
        head.Next.Next = new Node(3);
        head.Next.Next.Next = new Node(4);
        head.Next.Next.Next.Next = new Node(5);
        int s = 0;
        Node n = head;
        while (n != null) { s = s * 10 + n.V; n = n.Next; }
        return s;
    }

    /* a type from ANOTHER assembly: the interpreter must refuse this with a reason, not
     * run a wrong method. The CLR returns 0 (a List<int>(4) has no items). */
    public static int CrossProbe()
    {
        List<int> l = new List<int>(4);
        return l.Count;
    }

    /* allocation of a new array inside a method, element copy, field swap */
    public static int GrowProbe()
    {
        IntBag b = new IntBag(2);
        for (int i = 1; i <= 6; i++) b.Add(i * 7);
        return b.Sum();
    }
}
