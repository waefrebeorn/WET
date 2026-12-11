using System;
public struct MyType {
    int value;
    public MyType (int value) : this () { this.value = value; }
    public static MyType operator + (MyType a, MyType b) { return new MyType (a.value + b.value); }
    public override string ToString () { return "MyType(" + value + ")"; }
    public static bool operator == (MyType a, MyType b) { return a.value == b.value; }
    public static bool operator != (MyType a, MyType b) { return a.value != b.value; }
    public override bool Equals (object o) { return o is MyType && ((MyType)o).value == value; }
    public override int GetHashCode () { return value; }
}
enum MyEnum : byte { Value_0, Value_1, Value_2 }
enum MyEnumUlong : ulong { Value_0, Value_1, Value_2 }
class X {
    static void Check (Action a) {
        try { a (); Console.WriteLine ("no-throw"); }
        catch (OverflowException) { Console.WriteLine ("ovf"); }
        catch (Exception e) { Console.WriteLine ("other=" + e.GetType ().Name + ": " + e.Message); }
    }
    public static void Main () {
        checked {
            dynamic d = 5;
            int v = int.MaxValue;
            Check (() => { d += v; Console.WriteLine ("d=" + d); });
            d = new MyType (5);
            MyType v3 = new MyType (int.MaxValue);
            d += v3;
            Console.WriteLine ("mt=" + d);
        }
        dynamic d2 = (MyEnumUlong?) MyEnumUlong.Value_1;
        d2 += (byte) 1;
        Console.WriteLine ("ne=" + d2 + " eq=" + (d2 == (MyEnumUlong) MyEnumUlong.Value_2));
        dynamic d3 = MyEnum.Value_1;
        d3 += 1;
        Console.WriteLine ("e=" + d3);
    }
}
