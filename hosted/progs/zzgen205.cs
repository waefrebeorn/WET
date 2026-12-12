using System;

public static class Program
{
    public static int Main()
    {
        int?[] array = new int?[1];
        dynamic dn = 1;
        array[0] = dn;
        Console.WriteLine(array[0].HasValue ? array[0].Value.ToString() : "null");
        dynamic dn2 = 4;
        object o = dn2;
        Console.WriteLine(o);
        int? n = dn2;
        Console.WriteLine(n.HasValue ? n.Value.ToString() : "null");
        return 0;
    }
}
