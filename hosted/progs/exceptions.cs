using System;
using System.Collections.Generic;

class MyError : Exception
{
    public int Code;
    public MyError(string m, int c) : base(m) { Code = c; }
}

class Program
{
    static int Deep(int x)
    {
        if (x < 0) throw new ArgumentException("negative");
        if (x == 3) throw new MyError("three", 3);
        return x * 2;
    }

    static void Main()
    {
        try
        {
            Console.WriteLine(Deep(4));
            Console.WriteLine(Deep(-1));
        }
        catch (ArgumentException e)
        {
            Console.WriteLine("arg:" + e.Message);
        }
        finally
        {
            Console.WriteLine("finally1");
        }

        try
        {
            Deep(3);
        }
        catch (MyError e)
        {
            Console.WriteLine("mine:" + e.Message + ":" + e.Code);
        }
        catch (Exception)
        {
            Console.WriteLine("other");
        }

        int caught = 0;
        for (int i = -2; i < 5; i++)
        {
            try { Deep(i); }
            catch (MyError) { caught += 10; }
            catch (ArgumentException) { caught += 1; }
        }
        Console.WriteLine("caught=" + caught);

        try
        {
            try { throw new InvalidOperationException("inner"); }
            finally { Console.WriteLine("finally2"); }
        }
        catch (Exception e) { Console.WriteLine("outer:" + e.Message); }

        // using / IDisposable
        using (var r = new Res())
        {
            Console.WriteLine("in-using");
        }
        Console.WriteLine("after-using");

        Console.WriteLine("done");
    }
}

class Res : IDisposable
{
    public void Dispose() { Console.WriteLine("disposed"); }
}
