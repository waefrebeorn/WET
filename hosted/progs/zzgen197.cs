using System;
using System.Threading.Tasks;

public class Program
{
    static async Task<bool> Test4()
    {
        var a = new ushort[,] {
            { await Task.Factory.StartNew(() => (ushort)5), 50 },
            { 30, await Task.Factory.StartNew(() => (ushort)3) }
        };
        return a[0, 0] * a[1, 1] == 15;
    }

    public static int Main()
    {
        try { Console.WriteLine("r=" + Test4().Result); }
        catch (Exception e) { Console.WriteLine("EX " + e.GetType().FullName + ": " + e.Message); }
        return 0;
    }
}
