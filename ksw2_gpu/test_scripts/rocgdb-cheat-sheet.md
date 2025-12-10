# ROCgdb Cheat Sheet 
Launch ROCgdb with: 
```bash
rocgdb –-args <exe> <exe_args>
```

Initial setup inside rocgdb:
1. `set pagination off`
2. `set amdgpu precise-memory on`
3. `b abort`
4. `set non-stop on`
5. Set breakpoint at kernel with `b <kernel_name>`

After it breaks at kernel, run:
1. `info threads`
2. `thread <tid> (of wave of interest)`
3. `set scheduler-locking step`

This will step through the kernel code, and you can print variable values, etc.
* Use `n` to step into the code instruction by instruction
