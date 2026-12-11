using System;
using System.Threading;
class Impl<T> where T : class {
    public static object CE (TypedReference tr, object value, object comparand) {
        return Interlocked.CompareExchange (ref __refvalue (tr, T), (T) value, (T) comparand);
    }
}
class X {
    public static void Main () {
        var obj = "obj";
        var tr = __makeref (obj);
        var r = Impl<string>.CE (tr, "foo", null);
        Console.WriteLine ("r=" + r + " obj=" + obj);
    }
}
