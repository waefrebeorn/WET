// throw.il -- the exception paths the C# compiler will not emit.
//
// C# refuses `throw` of anything not derived from System.Exception, and every exception type
// lives in mscorlib, which a one-image interpreter cannot construct. So the throw half of
// the EH slice is authored in IL and assembled with ilasm, and the gate checks it against
// the ECMA-335 rules (II.25.4.6 handler entry, III.3.41 leave/endfinally) rather than
// against a CLR-printed number: the CLR refuses to run this assembly, by design.
.assembly extern mscorlib { .ver 4:0:0:0 }
.assembly throwfix { .ver 0:0:0:0 }

.class public auto ansi beforefieldinit Boom extends [mscorlib]System.Object
{
  .field public int32 Code
  .method public hidebysig specialname rtspecialname instance void .ctor(int32 c) cil managed
  {
    ldarg.0
    call instance void [mscorlib]System.Object::.ctor()
    ldarg.0
    ldarg.1
    stfld int32 Boom::Code
    ret
  }
}

.class public auto ansi beforefieldinit ThrowProbes extends [mscorlib]System.Object
{
  .field public static int32 N

  // try { throw new Boom(7) } catch (Boom b) { return b.Code }   -> 7
  .method public hidebysig static int32 ThrowProbe() cil managed
  {
    .locals init ([0] int32 r)
    .try
    {
      ldc.i4.7
      newobj instance void Boom::.ctor(int32)
      throw
      leave.s done
    }
    catch Boom
    {
      ldfld int32 Boom::Code
      stloc.0
      leave.s done
    }
    done:
    ldloc.0
    ret
  }

  // the finally runs during the unwind, then the outer catch sees the object -> 3 + 100
  .method public hidebysig static int32 FinallyOnThrow() cil managed
  {
    .locals init ([0] int32 r)
    .try
    {
      .try
      {
        ldc.i4.3
        newobj instance void Boom::.ctor(int32)
        throw
        leave.s done
      }
      finally
      {
        ldsfld int32 ThrowProbes::N
        ldc.i4.s 100
        add
        stsfld int32 ThrowProbes::N
        endfinally
      }
    }
    catch Boom
    {
      ldfld int32 Boom::Code
      ldsfld int32 ThrowProbes::N
      add
      stloc.0
      leave.s done
    }
    done:
    ldloc.0
    ret
  }
}
