using System;
using System.Threading.Tasks;

class Program
{
    // Every task here is already completed by the time it is awaited, so nothing needs a thread
    // pool or a continuation queued on one: the state machine, the builder and the awaiter are
    // all ordinary managed code, and that is exactly the part worth asking about.
    static async Task<int> AddAsync(int a, int b)
    {
        await Task.FromResult(0);
        return a + b;
    }

    static async Task<string> NameAsync(string s)
    {
        await Task.FromResult(0);
        return s.ToUpperInvariant() + "!";
    }

    static async Task NoResultAsync(int x)
    {
        await Task.FromResult(0);
        Console.WriteLine("ran " + x);
    }

    static void Main()
    {
        try { Body(); }
        catch (Exception e) { Console.WriteLine("caught: " + e.GetType().Name + ": " + e.Message); }
    }

    static void Body()
    {
        Task<int> t = AddAsync(2, 3);
        Console.WriteLine(t.IsCompleted);
        Console.WriteLine(t.Result);

        Task<string> s = NameAsync("wubu");
        Console.WriteLine(s.Result);

        Task n = NoResultAsync(7);
        n.Wait();
        Console.WriteLine(n.IsCompleted);

        Task<int> done = Task.FromResult(11);
        Console.WriteLine(done.Result);
        Console.WriteLine(done.Status);

        Task<int> a1 = AddAsync(1, 1);
        Task<int> a2 = AddAsync(2, 2);
        Console.WriteLine(a1.Result + a2.Result);
    }
}
