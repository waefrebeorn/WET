using System;
using System.Collections.Generic;
class C {
    public void M() {}
    public int Add(int a, string b) { return a; }
    public void Ref(ref int x, out string y) { y = null; }
    public T Gen<T>(T v, List<T> w) { return v; }
    public C(int x) {}
    public static void S() {}
    static void Main() {
        Console.WriteLine("M=[" + typeof(C).GetMethod("M") + "]");
        Console.WriteLine("Add=[" + typeof(C).GetMethod("Add") + "]");
        Console.WriteLine("Ref=[" + typeof(C).GetMethod("Ref") + "]");
        Console.WriteLine("Gen=[" + typeof(C).GetMethod("Gen") + "]");
        Console.WriteLine("ctor=[" + typeof(C).GetConstructors()[0] + "]");
        Console.WriteLine("S=[" + typeof(C).GetMethod("S") + "]");
        Console.WriteLine("Int=[ " + typeof(int).GetMethod("ToString", Type.EmptyTypes) + "]");
        Console.WriteLine("GL=[" + typeof(int[]).GetMethod("GetLength") + "]");
        Console.WriteLine("GV=[" + typeof(string).GetMethod("get_Length") + "]");
    }
}
