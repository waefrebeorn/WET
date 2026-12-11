using System;
using System.Collections.Generic;

public class Gen<T>
{
    public void M(List<T> xs, Dictionary<string, int> map, object o, string s, int[] a, T t, Gen<int> g)
    {
        throw new InvalidOperationException("x");
    }

    public static void GM<U>(U u, Func<U, bool> f)
    {
        throw new InvalidOperationException("y");
    }
}

public class Program
{
    public static int Main()
    {
        try { new Gen<string>().M(null, null, null, "s", null, "t", null); }
        catch (Exception e) { Console.WriteLine(e.ToString()); }
        try { Gen<string>.GM(1, null); }
        catch (Exception e) { Console.WriteLine(e.ToString()); }
        return 0;
    }
}
