using System;
class X {
    static void Main() {
        decimal z = 0M;
        Console.WriteLine("direct:[" + z + "]");
        Console.WriteLine("tostr:[" + z.ToString() + "]");
        Console.WriteLine("boxed:[" + (object)z + "]");
        Console.WriteLine("btype:" + ((object)z).GetType().Name);
        decimal[] a = new decimal[] { 0M, 5M };
        Console.WriteLine("arr0:[" + a[0] + "]");
        Console.WriteLine("arr0tostr:[" + a[0].ToString() + "]");
        Console.WriteLine("arr0boxed:[" + (object)a[0] + "]");
        Console.WriteLine("arr0type:" + ((object)a[0]).GetType().Name);
        Console.WriteLine("arr1:[" + a[1] + "]");
    }
}
