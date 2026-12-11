using System;
public struct MyType {
    int value;
    public MyType (int value) : this () { this.value = value; }
    public int Get () { return value; }
}
class X {
    static MyType Id (MyType a) { return a; }
    static int Sum (MyType a, MyType b) { return a.Get () + b.Get (); }
    public static void Main () {
        Console.WriteLine ("idtemp=" + Id (new MyType (7)).Get ());
        MyType a = new MyType (5), b = new MyType (7);
        Console.WriteLine ("sumnamed=" + Sum (a, b));
        Console.WriteLine ("sumtemp1=" + Sum (new MyType (5), b));
        Console.WriteLine ("sumtemp2=" + Sum (a, new MyType (7)));
        Console.WriteLine ("sumtempboth=" + Sum (new MyType (5), new MyType (7)));
    }
}
