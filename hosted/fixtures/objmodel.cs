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

/* ---- exception handling ---------------------------------------------------------
 * The two sources of truth here are different and that is deliberate:
 *
 *  - try/finally probes are compared against the CLR, which runs the same IL;
 *  - throw/catch CANNOT be, because every exception type lives in mscorlib and this
 *    interpreter loads one image -- a class derived from System.Exception needs a base
 *    constructor in another assembly, and the C# compiler refuses to emit `throw` of
 *    anything else. That half lives in hosted/fixtures/throw.il, assembled with ilasm, and
 *    is checked against the ECMA-335 rules (II.25.4.6, III.3.41) instead of the CLR.
 */
public class Boom
{
    public int Code;
    public Boom(int c) { Code = c; }
}

public static class Log
{
    public static int N;
    public static void Add() { N = N + 1; }
}

public static class EhProbes
{
    /* leave out of a try runs the finally, then returns the try's value */
    public static int FinallyProbe()
    {
        Log.N = 0;
        try { Log.Add(); return 5; }
        finally { Log.Add(); }
    }

    /* three iterations, one try/finally each: six increments */
    public static int FinallyLoopProbe()
    {
        Log.N = 0;
        for (int i = 0; i < 3; i++)
        {
            try { Log.Add(); }
            finally { Log.Add(); }
        }
        return Log.N;
    }

    /* nested finallys run inner-first: the digits say which ran in what order */
    public static int NestedFinallyProbe()
    {
        Log.N = 0;
        try
        {
            try { Log.Add(); }
            finally { Log.N = Log.N * 10 + 2; }
            Log.Add();
        }
        finally { Log.N = Log.N * 10 + 3; }
        return Log.N;
    }
}

/* ---- managed pointers ------------------------------------------------------------
 * A byref is a first-class value in this interpreter: `ref` parameters, `ref` locals and
 * element addresses all go through the same representation, so a callee writing through a
 * caller's `ref` argument is the same code path as a field store.
 */
public static class RefProbes
{
    /* ldarga + ldind + stind through a ref parameter */
    public static void Inc(ref int x) { x = x + 1; }

    public static int RefParamProbe()
    {
        int v = 41;
        Inc(ref v);
        Inc(ref v);
        return v;
    }

    /* ldelema: write through an element address, not through stelem */
    public static int ElemAddrProbe()
    {
        int[] t = new int[4];
        Inc(ref t[2]);
        Inc(ref t[2]);
        return t[2] * 10 + t[0];
    }

    /* ldobj/stobj on a field address: the copy path, not the field path */
    public static int ObjCopyProbe()
    {
        Point p = new Point(5, 6);
        Inc(ref p.Y);
        return p.Y * 10 + p.X;
    }
}

/* ---- value-type layout -----------------------------------------------------------
 * All-blittable structs, so Marshal.SizeOf and the managed size agree. bool/char are
 * deliberately absent: they are 1 and 2 bytes managed but 4 marshalled, so a struct holding
 * them has no single answer and the layout code refuses it instead of picking one.
 */
public struct Pair
{
    public int A;
    public int B;
}

public struct Big
{
    public long A;
    public int B;
}

public struct Nested
{
    public Pair P;
    public int C;
}

public struct WithRef
{
    public object O;
    public int N;
}

public struct Floats
{
    public double D;
    public float F;
}

public enum Colour
{
    Red = 1,
    Green = 2,
    Blue = 4
}

/* ---- structs as values -----------------------------------------------------------
 * The representation is a wobj whose slots are the fields, and copies at every load and
 * store. The probes are chosen so an aliasing bug is a wrong number, not a crash:
 * CopyProbe returns 109 when `Pt b = a` copies and 909 when it aliases.
 */
public struct Pt
{
    public int X;
    public int Y;

    public Pt(int x, int y) { X = x; Y = y; }

    public int Sum() { return X + Y; }
}

public struct Quad
{
    public Pt A;
    public int Tag;
}

public class Holder
{
    public Pt P;
    public Quad Q;
}

public static class StructProbes
{
    /* `Pt b = a; b.X = 9;` -- 109 if the assignment copied, 909 if it aliased */
    public static int CopyProbe()
    {
        Pt a = new Pt(1, 2);
        Pt b = a;
        b.X = 9;
        return a.X * 100 + b.X;
    }

    /* default(Pt) is initobj through the address, then fields are written */
    public static int InitObjProbe()
    {
        Pt p = default(Pt);
        p.X = 3;
        p.Y = 4;
        return p.Sum();
    }

    /* `h.P.X = 50` compiles to ldflda Holder::P + stfld Pt::X: the object argument of stfld
     * is a managed pointer, not a reference */
    public static int FieldProbe()
    {
        Holder h = new Holder();
        h.P = new Pt(5, 6);
        h.P.X = 50;
        return h.P.Sum();
    }

    /* a struct inside a struct, mutated through a field path */
    public static int NestedProbe()
    {
        Holder h = new Holder();
        h.Q = new Quad();
        h.Q.A = new Pt(1, 2);
        h.Q.A.Y = 20;
        h.Q.Tag = 7;
        return h.Q.A.X + h.Q.A.Y * 10 + h.Q.Tag * 100;
    }

    /* an instance method called on a struct local: `this` is the address of the local */
    public static int MethodProbe()
    {
        Pt p = new Pt(11, 22);
        return p.Sum();
    }
}

/* ---- calls into another assembly ---------------------------------------------------
 * These compile to `call` against a MemberRef whose parent is a TypeRef into mscorlib. A
 * one-image interpreter refuses them; with mscorlib registered as a second image they resolve
 * to a MethodDef with IL and this interpreter runs mscorlib's own code.
 */
public static class BclProbes
{
    public static int AbsProbe()
    {
        return System.Math.Abs(-7) + System.Math.Abs(5);
    }

    public static int MinProbe()
    {
        return System.Math.Min(11, 4) * 100 + System.Math.Max(11, 4);
    }
}

/* ---- string intrinsics -------------------------------------------------------------
 * System.String's members are [MethodImpl(InternalCall)]: no IL body exists in any managed
 * assembly, so the interpreter supplies them from a table and the CLR supplies the oracle.
 * Every probe here compares a number the CLR computed from the same IL.
 */
public static class StrProbes
{
    public static int LengthProbe()
    {
        string s = "hello";
        return s.Length;
    }

    public static int CharProbe()
    {
        string s = "hello";
        return s[1] + s[4];
    }

    public static int ConcatProbe()
    {
        string a = "ab";
        string b = "cde";
        string c = a + b;
        return c.Length * 1000 + c[4];
    }

    public static int EqualsProbe()
    {
        string a = "abc";
        string b = a.Substring(0);          /* same content, a different object */
        int r = (a == b) ? 100 : 0;
        r += (a != "abd") ? 10 : 0;
        r += (a.GetHashCode() == b.GetHashCode()) ? 1 : 0;
        return r;
    }

    public static int SubstringProbe()
    {
        string s = "abcdef";
        string t = s.Substring(2, 3);
        return t.Length * 100 + t[0];
    }

    public static int SubstringOpenProbe()
    {
        string s = "abcdef";
        string t = s.Substring(4);
        return t.Length * 100 + t[1];
    }
}

/* ToString on a type that does not override it is the type's own name -- an intrinsic in any
 * runtime, because System.Object::ToString is an InternalCall method.
 */
public static class ObjProbes
{
    public static int ToStringProbe()
    {
        Point p = new Point(1, 2);
        string s = p.ToString();
        return s.Length * 1000 + s[0];
    }

    public static int StrToStringProbe()
    {
        string a = "abc";
        string b = a.ToString();
        return b.Length * 1000 + b[2];
    }
}

/* A loop, so interpreter throughput is measurable: this is 2000 iterations of arithmetic and
 * one call, and the CLR's answer is the oracle for both speed and correctness.
 */
public static class LoopProbes
{
    public static int SumProbe()
    {
        int s = 0;
        for (int i = 0; i < 2000; i++) s += i & 7;
        return s;
    }

    public static int CallProbe()
    {
        int s = 0;
        for (int i = 0; i < 500; i++) s += Helper(i);
        return s;
    }

    private static int Helper(int x) { return (x & 3) + 1; }

    /* Throughput: 20,000 interpreted calls, which is where the metadata parse cost showed up
     * before the parse cache (each call used to re-parse the whole assembly). */
    public static int BenchProbe()
    {
        int s = 0;
        for (int i = 0; i < 20000; i++) s += Helper(i);
        return s;
    }
}

/* Reference identity. The runtime interns string literals -- two `ldstr` of the same text hand
 * back the same object -- while every box is a new object. Both directions are probes because a
 * reimplementation that "fixes" boxing identity passes the first and fails the second.
 */
public static class IdentityProbes
{
    public static int InternProbe()
    {
        string a = "intern-me";
        string b = FromLoop();
        return object.ReferenceEquals(a, b) ? 1 : 0;
    }

    private static string FromLoop()
    {
        string s = null;
        for (int i = 0; i < 3; i++) s = "intern-me";
        return s;
    }

    public static int BoxIdentityProbe()
    {
        object a = 5;
        object b = 5;
        return object.ReferenceEquals(a, b) ? 1 : 0;
    }
}

/* `checked` arithmetic: these compile to add.ovf / mul.ovf / sub.ovf, which throw
 * System.OverflowException. A catch clause naming a BCL type is a TypeRef into mscorlib, so the
 * fixture also pins that a TypeRef catch matches by name -- and that a broad
 * `catch (System.Exception)` catches a runtime-raised exception too.
 */
public static class CheckedProbes
{
    public static int AddProbe()
    {
        int a = int.MaxValue;
        try { return checked(a + 1); }
        catch (System.OverflowException) { return 42; }
    }

    public static int NoOverflowProbe()
    {
        int a = 100;
        return checked(a + 1);
    }

    public static int MulProbe()
    {
        long a = long.MaxValue;
        try { long r = checked(a * 2); return (int)r; }
        catch (System.OverflowException) { return 43; }
    }

    public static int SubProbe()
    {
        int a = int.MinValue;
        try { return checked(a - 1); }
        catch (System.Exception) { return 44; }
    }
}

/* ---- delegates ---------------------------------------------------------------------
 * A delegate is an object holding (target, method). `Func<int,int> f = Twice;` compiles to
 * ldftn + newobj Func`2::.ctor, and `f(42)` to callvirt Func`2::Invoke -- a call the
 * interpreter cannot resolve from this image alone, because the ctor and Invoke live in
 * mscorlib (a second image, and in the CLR they are InternalCall).
 */
public static class DelegateProbes
{
    private static int Twice(int x) { return x * 2; }

    /* ldftn on a static method, then Invoke */
    public static int StaticProbe()
    {
        System.Func<int, int> f = Twice;
        return f(42);
    }

    /* a delegate over an INSTANCE method: the delegate carries the target object and Invoke
     * must pass it as `this`; Point::Sum ignores its argument, so the value comes from the
     * captured target (20 + 22) */
    public static int InstanceProbe()
    {
        Point p = new Point(20, 22);
        System.Func<int> f = p.Sum;
        return f();
    }
}

/* ---- interfaces ---------------------------------------------------------------------
 * callvirt against an Interface MethodDef is resolved through the type's interface map, not
 * by name on the class: the same interface token must land on different methods for
 * different concrete types.
 */
public interface IShape
{
    int Area();
}

public class Sq : IShape
{
    public int S;
    public Sq(int s) { S = s; }
    public int Area() { return S * S; }
}

public class Rect : IShape
{
    public int W;
    public int H;
    public Rect(int w, int h) { W = w; H = h; }
    public int Area() { return W * H; }
}

public static class InterfaceProbes
{
    /* 5*5 + 8*11 */
    public static int DispatchProbe()
    {
        IShape a = new Sq(5);
        IShape b = new Rect(8, 11);
        return a.Area() + b.Area();
    }

    /* an interface reference to a STRUCT: the value is boxed, and the call must reach the
     * boxed copy (3*3) */
    public static int BoxedDispatchProbe()
    {
        IShape s = new Sq(3);
        return s.Area();
    }
}

/* ---- foreach, using, and a virtual call through object ------------------------------ */
public class Res : System.IDisposable
{
    public static int Disposed;
    public int Id;
    public Res(int id) { Id = id; }
    public void Dispose() { Disposed = Disposed + Id; }
}

public static class FlowProbes
{
    /* foreach over an int[] is a plain indexed loop: ldlen + ldelem.i4 */
    public static int ForeachArrayProbe()
    {
        int[] a = new int[] { 1, 2, 3, 4 };
        int s = 0;
        foreach (int v in a) s = s + v * 10;
        return s;
    }

    /* `using` is try/finally around a callvirt to IDisposable::Dispose; the finally must run
     * and the call must reach Res::Dispose, which accumulates into a static field */
    public static int UsingProbe()
    {
        Res.Disposed = 0;
        using (Res r = new Res(9)) { Res.Disposed = Res.Disposed + 1; }
        return Res.Disposed;
    }

    /* ToString through a virtual call on a struct boxes the value first */
    public static int StructToStringProbe()
    {
        Pt p = new Pt(6, 7);
        return p.ToString().Length;
    }
}

/* A struct that OVERRIDES ToString: `t.ToString()` then compiles to
 * `constrained. Tagged; callvirt object::ToString()`, and the ECMA-335 rule is that the call
 * goes straight to Tagged::ToString with the address as `this` -- no boxing. */
public struct Tagged
{
    public int V;
    public Tagged(int v) { V = v; }
    public override string ToString() { return V > 0 ? "pos" : "neg"; }
}

public static class ConstrainedProbes
{
    /* constrained. Tagged + callvirt object::ToString reaches Tagged::ToString directly;
     * "pos" has length 3 */
    public static int OverrideProbe()
    {
        Tagged t = new Tagged(7);
        return t.ToString().Length;
    }

    /* a generic method over a value type: `T.ToString()` inside the method body is
     * `constrained. !!T callvirt object::ToString()` */
    public static int GenericProbe()
    {
        return Show<Tagged>(new Tagged(-1));
    }

    private static int Show<T>(T v)
    {
        return v.ToString().Length;
    }

    /* two type parameters, so the binding has to carry a LIST and `!!1` has to index it */
    public static int TwoArgProbe()
    {
        return Pair<Tagged, Tagged>(new Tagged(1), new Tagged(-2));
    }

    private static int Pair<T, U>(T a, U b)
    {
        return a.ToString().Length * 100 + b.ToString().Length;
    }

    /* the same generic method over a REFERENCE type: `constrained. !!T` on a class is a
     * no-op and the callvirt runs on the pointer directly, so this must not take the box */
    public static int RefArgProbe()
    {
        return Show<string>("abcd");
    }

    /* a generic call whose ARGUMENT is another instantiation's result: two bindings in flight
     * at once, the inner one popped before the outer method body runs */
    public static int NestedGenericProbe()
    {
        return Show<Tagged>(new Tagged(Pair<Tagged, Tagged>(new Tagged(2), new Tagged(3)) - 3));
    }
}

/* Shapes the VM claims and no probe had exercised. Every value is verified against the CLR at
 * run time by tools/probe_matrix.py, so a wrong answer here is a disagreement with the CLR,
 * not a guess about it. */
public class IntBox
{
    private int v;
    public IntBox(int x) { v = x; }
    public int Get() { return v; }
}

public class StrBox
{
    private string v;
    public StrBox(string x) { v = x; }
    public string Show() { return "s:" + v; }
}

public static class WideProbes
{
    /* jagged allocation: an array whose elements are arrays -- two ldelem/stelem levels */
    public static int JaggedProbe()
    {
        int[][] a = new int[3][];
        for (int i = 0; i < 3; i++) { a[i] = new int[2]; a[i][0] = i; a[i][1] = i * 10; }
        int s = 0;
        for (int i = 0; i < 3; i++) s = s + a[i][0] * 100 + a[i][1];
        return s;
    }

    /* a multi-dimensional array: the shape comes from newobj on a TypeSpec, the element access
     * from ::Get/::Set, and the address from ::Address + stind (which is what `m[1,2] = 7`
     * compiles to). Rank/GetLength answer what the allocation was given. */
    public static int Array2DProbe()
    {
        int[,] m = new int[2, 3];
        m[0, 1] = 5;
        m[1, 2] = 7;
        int r = m.Rank * 1000 + m.GetLength(0) * 100 + m.GetLength(1) * 10;
        return r + m[0, 1] + m[1, 2];
    }

    /* a generic type declared in THIS assembly: the ctor, the field and the method all name
     * the open type Box`1 through a TypeSpec, and `constrained. !0` on a reference field is a
     * no-op that must not be mistaken for a value-type box. */
    public static int GenericProbe()
    {
        IntBox b = new IntBox(41);
        StrBox s = new StrBox("abc");
        return b.Get() + s.Show().Length;
    }

    /* an out-of-range read must raise IndexOutOfRangeException and the catch must run */
    public static int BoundsProbe()
    {
        int[] a = new int[2];
        try { return a[5]; }
        catch (System.IndexOutOfRangeException) { return 42; }
    }

    /* a string switch compiles to a compare chain, not to an integer jump table */
    public static int StringSwitchProbe()
    {
        string k = "gamma";
        switch (k)
        {
            case "alpha": return 1;
            case "beta": return 2;
            case "gamma": return 3;
            default: return 0;
        }
    }

    /* long arithmetic above 32 bits, and a narrowing conversion that must truncate */
    public static int LongProbe()
    {
        long a = 3000000000L;
        long b = a + 2000000000L;
        return (int)(b / 1000000000L) + (int)(b % 7);
    }

    /* the two halves of LongProbe, split so a disagreement names its operator */
    public static int LongDivProbe()
    {
        long b = 3000000000L + 2000000000L;
        return (int)(b / 1000000000L);
    }

    public static int LongRemProbe()
    {
        long b = 3000000000L + 2000000000L;
        return (int)(b % 7);
    }

    /* the same two conversions, but each into its own local: if this agrees and LongProbe
     * does not, the defect is in one expression's operand handling, not in div or rem */
    public static int LongSplitProbe()
    {
        long b = 3000000000L + 2000000000L;
        int d = (int)(b / 1000000000L);
        int m = (int)(b % 7);
        return d + m;
    }

    /* the same sum with the operands swapped: a stack-order fault gives the same answer,
     * an evaluation-order fault does not */
    public static int LongSwapProbe()
    {
        long b = 3000000000L + 2000000000L;
        return (int)(b % 7) + (int)(b / 1000000000L);
    }

    /* unchecked wrap of uint, then a test that only holds if the value stayed unsigned */
    public static int UIntProbe()
    {
        uint u = 0xFFFFFFFEu;
        u = unchecked(u + 3u);
        return (u == 1u) ? 11 : 0;
    }

    /* char arithmetic and comparison: char is an unsigned 16-bit value, not a byte */
    public static int CharArithProbe()
    {
        char c = 'A';
        c = (char)(c + 2);
        return (c > 'A') ? c - 'A' + 100 : 0;
    }

    /* truncation toward zero for both signs: (int) of a double is not floor */
    public static int TruncProbe()
    {
        double d = -2.9;
        double e = 2.9;
        return (int)d * 10 + (int)e;
    }

    /* boxing a primitive: `(object)5` is a boxed Int32, and ToString on it is Int32::ToString
     * -- a different path from every struct probe so far, because the box has no TypeDef row
     * in this image (the type lives in mscorlib) */
    public static int BoxedIntProbe()
    {
        object o = 12345;
        string s = o.ToString();
        return s.Length * 100 + (s[0] - '0');
    }

    /* the edges of the integer formatter: a negative, the minimum, an unsigned value whose
     * digits do not fit in 31 bits, and a long above 2^32 */
    public static int BoxedNegProbe()
    {
        object o = -42;
        return o.ToString().Length * 100 + (o.ToString()[0] == '-' ? 1 : 0);
    }

    public static int BoxedMinProbe()
    {
        object o = int.MinValue;
        return o.ToString().Length;
    }

    public static int BoxedUIntProbe()
    {
        object o = 4000000000u;
        return o.ToString().Length;
    }

    public static int BoxedLongProbe()
    {
        object o = 5000000000L;
        return o.ToString().Length * 10 + (int)(o.ToString()[0] - '0');
    }

    /* bool and char are formatted by the CLR as True/False and as one code unit */
    public static int BoxedBoolProbe()
    {
        object o = true;
        return o.ToString().Length * 10 + (o.ToString()[0] == 'T' ? 1 : 0);
    }

    public static int BoxedCharProbe()
    {
        object o = 'Q';
        return (int)o.ToString()[0];
    }

    /* a byte keeps its own identity: 200 is 200, and the same box as an sbyte is -56 */
    public static int BoxedByteProbe()
    {
        object b = (byte)200;
        object s = (sbyte)-56;
        return b.ToString().Length * 100 + s.ToString().Length;
    }

    /* a boxed double formats through the same G15 path as a direct call */
    public static int BoxedDoubleProbe()
    {
        object o = 2.5;
        return o.ToString().Length;
    }

    /* .NET Framework's Double.ToString() is G15, and these are the shapes that pin it down:
     * a fraction, a repeating decimal (15 significant digits), both exponent thresholds, the
     * smallest and largest finite values, and -0.0 printing "0". */
    public static int DblFracProbe()  { double d = 2.5;            return d.ToString().Length * 100 + (d.ToString()[2] - '0'); }
    public static int DblThirdProbe() { double d = 1.0 / 3.0;      return d.ToString().Length; }
    public static int DblBigProbe()   { double d = 1e20;           return d.ToString().Length * 100 + (d.ToString()[0] - '0'); }
    public static int DblSmallProbe() { double d = 1e-5;           return d.ToString().Length * 100 + (d.ToString()[2] - '0'); }
    public static int DblFrac2Probe() { double d = 12345.6789;     return d.ToString().Length; }
    public static int DblEpsProbe()   { double d = double.Epsilon; return d.ToString().Length; }
    public static int DblMaxProbe()   { double d = double.MaxValue;return d.ToString().Length; }
    public static int DblNegZeroProbe(){ double d = -0.0;          return d.ToString().Length; }
    public static int DblNaNProbe()   { double d = double.NaN;     return d.ToString().Length; }
    public static int DblIntProbe()   { double d = 1.0;            return d.ToString().Length; }
    public static int DblP15Probe()   { double d = 1e15;           return d.ToString().Length; }
    public static int DblNear15Probe(){ double d = 999999999999999.0; return d.ToString().Length; }

    /* a direct call, no box: `(12345).ToString()` is `call instance string
     * System.Int32::ToString()`, a MemberRef on an external type */
    /* An object of a FRAMEWORK type, allocated by this interpreter: the slot count has to come
     * from mscorlib's own field table, because the constructor that runs indexes its fields by
     * mscorlib's numbering. Before that, newobj of an external type was refused outright. */
    public static int ExternalObjectProbe()
    {
        System.Exception e = new System.Exception("plain");
        string m = e.Message;                       /* Exception.get_Message runs mscorlib IL */
        return m.Length * 10 + (m == "plain" ? 1 : 0);
    }

    /* GetType() is InternalCall, and Name/FullName are declared on MemberInfo, not Type.
     * Both are answered from the object's own type row in its own image. */
    public static int TypeNameProbe()
    {
        System.Exception e = new System.InvalidOperationException("x");
        string n = e.GetType().Name;                /* InvalidOperationException */
        string f = e.GetType().FullName;
        string s = e.GetType().ToString();
        int ok = (n == "InvalidOperationException" ? 1 : 0)
               + (f == "System.InvalidOperationException" ? 2 : 0)
               + (s == "System.InvalidOperationException" ? 4 : 0);
        return ok * 100 + n.Length;
    }

    /* String.Format. The CLR runs this through mscorlib's FormatHelper into a
     * StringBuilder, and this interpreter used to LOOP there (it cannot lay out a
     * framework object). The grammar is implemented directly instead; this probe pins
     * the parts the CLR and this implementation agree on, as a number. */
    public static int FormatProbe()
    {
        string a = string.Format("x{0}y{1}z", 5, "q");       /* x5yqz   */
        string b = string.Format("{{a}} {0}", 9);            /* {a} 9   */
        string c = string.Format("{1}{0}", "b", "a");        /* ab      */
        string d = string.Format("{0}", 3.5);                /* 3.5     */
        string e = string.Format("{0}{0}{0}", "z");          /* zzz     */
        int n = a.Length + b.Length + c.Length + d.Length + e.Length;
        int bad = 0;
        try { string.Format("{2}", 1); }                     /* past the args */
        catch (System.FormatException) { bad += 1; }
        try { string.Format("{x}", 1); }                     /* not an index */
        catch (System.FormatException) { bad += 2; }
        return n * 10 + bad;
    }

    public static int IntToStringProbe()
    {
        int v = 12345;
        string s = v.ToString();
        return s.Length * 100 + (s[4] - '0');
    }

    /* direct calls on the other primitive families, each through `ldloca` + call */
    public static int PrimToStringProbe()
    {
        long l = 5000000000L;
        byte b = (byte)200;
        uint u = 4000000000u;
        char c = 'Z';
        bool t = false;
        return l.ToString().Length * 10000
             + b.ToString().Length * 1000
             + u.ToString().Length * 100
             + ((int)c.ToString()[0] % 10) * 10
             + (t.ToString().Length);
    }

    /* unbox.any back to int: the value must round-trip through the box */
    public static int UnboxProbe()
    {
        object o = 4321;
        int v = (int)o;
        return v / 1000;
    }

    /* the CLR raises these itself, and C# catches them: a null receiver and a zero divisor
     * must be managed exceptions rather than interpreter refusals */
    public static int NullCatchProbe()
    {
        string s = null;
        try { return s.Length; }
        catch (System.NullReferenceException) { return 7; }
    }

    public static int DivZeroProbe()
    {
        int z = 0;
        try { return 100 / z; }
        catch (System.DivideByZeroException) { return 9; }
    }

    public static int NullArrayProbe()
    {
        int[] a = null;
        try { return a.Length; }
        catch (System.NullReferenceException) { return 5; }
    }

    /* an explicit interface implementation: the call must reach the interface slot of a
     * method whose metadata name is `WideProbes.IFace.Do`, with `this` as the receiver */
    public static int ExplicitIfaceProbe()
    {
        IFace f = new ExplicitImpl();
        return f.Do(4);
    }

    /* A box around a REFERENCE is identity: `box !!T` with T=string must not wrap the string, or
     * `Eq2("alpha","alpha")` compares a boxed string against a string and answers False. That is a
     * wrong VALUE rather than a refusal, so only a probe that asks the question can see it. */
    public static int BoxRefIdentityProbe()
    {
        return Eq2("alpha", "alpha") && !Eq2("alpha", "bravo") && Eq2<object>("a", "a") ? 1 : 0;
    }
    private static bool Eq2<T>(T a, T b) { return a.Equals(b); }

    /* `ldc.r4`'s immediate is the float's BIT PATTERN, four bytes read back as an integer: widening
     * it instead turned 1.5f into 1069547520.0, which printed and hashed as that integer. */
    public static int FloatValueProbe()
    {
        object o = 1.5f;
        return o.ToString() == "1.5" ? (int)(1.5f * 2.0f * 10.0f) : -1;
    }

    /* Single.GetHashCode is the bit pattern as an int (the CLR's own answer, unlike String's
     * documented FNV substitute): 1.5f hashes to 1069547520. */
    public static int FloatHashProbe() { return 1.5f.GetHashCode(); }

    /* Char.GetHashCode is `v | (v << 16)`, not the code unit itself. */
    public static int CharHashShiftProbe() { return 'A'.GetHashCode() ^ 'z'.GetHashCode(); }

    /* `where T : IComparable<T>` is `constrained. !!T callvirt IComparable<T>::CompareTo`: the
     * interface member has no body anywhere, the receiver's own CompareTo answers, and for the
     * floating kinds NaN orders below everything while comparing equal to itself. */
    public static int ComparableProbe()
    {
        return Cmp2(3, 9) * 100 + Cmp2(9, 3) * 10 + Cmp2(4, 4) +
               Cmp2(0.0 / 0.0, 1.0) * 7 + Cmp2(2.5, 2.5) * 3 + Cmp2(4294967297L, 4294967297L);
    }
    private static int Cmp2<T>(T a, T b) where T : System.IComparable<T> { return a.CompareTo(b); }
}

public interface IFace { int Do(int x); }

public sealed class ExplicitImpl : IFace
{
    int IFace.Do(int x) { return x * 3 + 1; }
}

