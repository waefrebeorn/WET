using System;
public struct MyType {
    int value;
    public MyType(int value) { this.value = value; }
    public static MyType operator +(MyType a, MyType b) { return new MyType(a.value + b.value); }
    public override string ToString() { return "MyType(" + value + ")"; }
}
enum MyEnumUlong : ulong { Value_0, Value_1, Value_2 }
class X {
    static void Check(Action a) { try { a(); } catch (OverflowException) { Console.WriteLine("ovf"); } }
    static void Main() {
        checked {
            dynamic d = 5;
            int v = int.MaxValue;
            Check(() => { d += v; });                 // overflow on d, caught
            d = (MyType) new MyType(5);               // cast reassign (fresh bind)
            MyType v3 = new MyType(2);
            d += v3;
            Console.WriteLine("mt=" + d);
        }
        dynamic d2 = (MyEnumUlong?) MyEnumUlong.Value_1;
        d2 += (byte) 1;
        Console.WriteLine("ne=" + d2);
    }
}