using System;
using System.Collections.Generic;

// Devil: nested generic definitions, variance casts, IsGenericTypeDefinition
// three-shape answers (CLR: C<int>.NG<> true, C<int>.N false, C<>.N true).
class C<T> {
    public class N<U> { public T t; public U u; }
    public class M { public T t; }
}
class P {
    static void Main() {
        Console.WriteLine(typeof(C<>.N<>).IsGenericTypeDefinition);
        Console.WriteLine(typeof(C<int>.M).IsGenericTypeDefinition);
        Console.WriteLine(typeof(C<>).IsGenericTypeDefinition);
        Console.WriteLine(typeof(C<int>.N<string>).IsGenericTypeDefinition);
        IEnumerable<object> io = new List<string> { "a", "b" };
        int n = 0;
        foreach (object o in io) { Console.Write(o); n++; }
        Console.WriteLine(n);
        object[] arr = new string[] { "x" };
        Console.WriteLine(((IEnumerable<string>)arr).GetType().Name);
    }
}
