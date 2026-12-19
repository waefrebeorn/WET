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
            d = new MyType(5);                        // plain reassign
            MyType v3 = new MyType(2);
            d += v3;                                  // MyType += on reused d (poisons)
            Console.WriteLine("mt=" + d);
            d = (int) 7;                              // plain int reassign AFTER poison - does it clear?
            Console.WriteLine("d2=" + d);
        }
        dynamic d2 = (MyEnumUlong?) MyEnumUlong.Value_1;
        d2 += (byte) 1;
        Console.WriteLine("ne=" + d2);
    }
}