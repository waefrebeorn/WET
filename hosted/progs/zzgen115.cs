using System;
using System.Collections.Generic;

class Test
{
    public static int Main()
    {
        Type t3 = typeof(Func<object, object, object>);
        Type t4 = typeof(Func<object, object, object, object>);
        Console.WriteLine("t3==t4: " + (t3 == t4));
        Console.WriteLine("t3eq: " + t3.Equals(t4));
        Console.WriteLine("h3eq4: " + (t3.GetHashCode() == t4.GetHashCode()));
        var d = new Dictionary<Type, int>();
        d[t3] = 3;
        d[t4] = 4;
        Console.WriteLine("d3: " + d[t3]);
        Console.WriteLine("d4: " + d[t4]);
        Console.WriteLine("cnt: " + d.Count);
        // reflection-minted handles, the MakeGenericType road
        Type m3 = typeof(Func<,,>).MakeGenericType(typeof(object), typeof(object), typeof(object));
        Type m4 = typeof(Func<,,,>).MakeGenericType(typeof(object), typeof(object), typeof(object), typeof(object));
        Console.WriteLine("m3eq4: " + m3.Equals(m4));
        Console.WriteLine("m3eqt3: " + m3.Equals(t3));
        var d2 = new Dictionary<Type, int>();
        d2[m4] = 44;
        int v;
        Console.WriteLine("find3in2: " + d2.TryGetValue(m3, out v) + " v=" + v);
        d2[m3] = 33;
        Console.WriteLine("d2cnt: " + d2.Count);
        Console.WriteLine("d2m4: " + d2[m4]);
        return 0;
    }
}
