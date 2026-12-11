using System;
using System.Collections.Generic;
struct K {
    public object a;
    public object b;
    public K(object a, object b) { this.a = a; this.b = b; }
}
class P {
    static void Main() {
        var d = new Dictionary<K, int>();
        object x = "hello", y = 42;
        var k1 = new K(x, y);
        var k2 = new K(x, y);
        d[k1] = 7;
        int v;
        bool ok = d.TryGetValue(k2, out v);
        Console.WriteLine("tryget=" + ok + " v=" + v);
        Console.WriteLine("eq=" + k1.Equals(k2));
        Console.WriteLine("hashEq=" + (k1.GetHashCode() == k2.GetHashCode()));
        Console.WriteLine("boxeq=" + object.Equals(k1, k2));
    }
}
