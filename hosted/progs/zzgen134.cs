using System;
using System.Reflection;
class B {
    public void Set(ref int t) { t = 42; }
    public void SetObj(ref object t) { t = "hi"; }
}
class A<T> {
    public void Set(ref T t) { t = default(T); }
    public void Set42(ref T t) { t = (T)(object)42; }
}
class P {
    static void Main() {
        object b = new B();
        object[] a1 = new object[] { 5 };
        typeof(B).GetMethod("Set").Invoke(b, a1);
        Console.WriteLine("B.Set=" + a1[0]);
        object[] a2 = new object[] { null };
        typeof(B).GetMethod("SetObj").Invoke(b, a2);
        Console.WriteLine("B.SetObj=" + a2[0]);
        object a = new A<int>();
        object[] a3 = new object[] { 5 };
        typeof(A<int>).GetMethod("Set").Invoke(a, a3);
        Console.WriteLine("A.Set=" + a3[0]);
        object[] a4 = new object[] { 5 };
        typeof(A<int>).GetMethod("Set42").Invoke(a, a4);
        Console.WriteLine("A.Set42=" + a4[0]);
    }
}
