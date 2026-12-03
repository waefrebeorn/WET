using System;
using System.Reflection;
using System.Threading.Tasks;

// Measuring `MethodInfo.Invoke` on an async method: the reference CLR returns the Task the state
// machine started, NOT null -- and `Task.WaitAll(new[] { t })` throws ArgumentException when it
// gets a null element. test-async-16/17/20 fail exactly there.
class Probe
{
    async Task<int> AsyncInt () { await Task.Yield (); return 7; }
    async Task Plain () { await Task.Yield (); }
    int Sync () { return 3; }

    public static int Main ()
    {
        var p = new Probe ();
        MethodInfo m1 = typeof (Probe).GetMethod ("AsyncInt", BindingFlags.Instance | BindingFlags.NonPublic);
        object t1 = m1.Invoke (p, null);
        Console.WriteLine ("async Task<int> -> " + (t1 == null ? "null" : t1.GetType ().Name));

        MethodInfo m2 = typeof (Probe).GetMethod ("Plain", BindingFlags.Instance | BindingFlags.NonPublic);
        object t2 = m2.Invoke (p, null);
        Console.WriteLine ("async Task     -> " + (t2 == null ? "null" : t2.GetType ().Name));

        MethodInfo m3 = typeof (Probe).GetMethod ("Sync", BindingFlags.Instance | BindingFlags.NonPublic);
        object v3 = m3.Invoke (p, null);
        Console.WriteLine ("sync int       -> " + (v3 == null ? "null" : v3.GetType ().Name + " " + v3));

        var arr = new Task[] { t1 as Task };
        Console.WriteLine ("WaitAll 1000   -> " + Task.WaitAll (arr, 1000));
        return 0;
    }
}