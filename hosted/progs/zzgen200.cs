using System;
using System.Collections;

public class Program
{
    public static int Main()
    {
        Type ia = typeof(IEnumerable);
        Type arr = typeof(int[]);
        Type arr2 = new int[0].GetType();
        Console.WriteLine("ia.IsAssign(arr)=" + ia.IsAssignableFrom(arr));
        Console.WriteLine("ia.IsAssign(arr2)=" + ia.IsAssignableFrom(arr2));
        Console.WriteLine("arr2==arr=" + (arr2 == arr));
        Console.WriteLine("obj.IsAssign(arr)=" + typeof(object).IsAssignableFrom(arr));
        Console.WriteLine("IList.IsAssign(arr)=" + typeof(System.Collections.IList).IsAssignableFrom(arr));
        Console.WriteLine("arr.IsAssign(intarr)=" + arr.IsAssignableFrom(typeof(int[])));
        return 0;
    }
}
