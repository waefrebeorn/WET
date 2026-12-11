using System;
public class A<T> {
    public U Custom<U>(out U u) { u = default(U); return default(U); }
}
public static class P {
    static void Foo<Z>() {
        dynamic a = new A<Z>();
        Z z;
        a.Custom(out z);
        Console.WriteLine("z=" + (object)z);
    }
    public static void Main() { Foo<int>(); Console.WriteLine("done"); }
}
