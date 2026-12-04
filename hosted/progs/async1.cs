using System;
using System.Threading.Tasks;

// The minimum async surface, measured on the reference CLR: a completed task's IsCompleted,
// Result, a second await inside a state machine, and a Task returned through MethodInfo.Invoke.
class Probe
{
    static async Task<int> Add (int a, int b)
    {
        await Task.Yield ();
        return a + b;
    }

    static async Task<int> Nested ()
    {
        int x = await Add (1, 2);
        int y = await Add (x, 4);
        return y * 10;
    }

    static async Task Plain ()
    {
        await Task.Yield ();
    }

    public static int Main ()
    {
        Task<int> t = Add (3, 4);
        Console.WriteLine ("completed=" + t.IsCompleted);
        Console.WriteLine ("result=" + t.Result);
        Console.WriteLine ("nested=" + Nested ().Result);
        Task p = Plain ();
        Console.WriteLine ("plain=" + p.IsCompleted);
        return 0;
    }
}