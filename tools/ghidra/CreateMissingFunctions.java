// Create the functions that auto-analysis left out. Post-script:
//   analyzeHeadless ... -postScript CreateMissingFunctions.java
//
// Ghidra's analysis order is not deterministic, and on some runs it leaves
// call targets as bare code with no function (Phase 2 saw 24 of them, each
// with callers). Static recompilation needs every entry, so this script:
//   1. makes every target of a call instruction in .text a function start;
//   2. makes every .text address that an instruction takes as a value (a
//      PARAM or DATA reference, such as the RWS class factory MakeNew
//      callbacks) a function start, when it is not inside a function yet;
//   3. makes vtable slots function starts, disassembling them first: about
//      1,600 virtual methods are reachable only through a vtable, and
//      auto-analysis never disassembles them. Cold Winter is built with
//      GCC 2.9x without RTTI and without vtable thunks, so a vtable is an
//      array of 8-byte entries {delta word, function pointer}. A data word
//      that points into .text outside any function (at an instruction or at
//      bytes not disassembled yet) counts as a vtable slot when the words
//      before and after it are deltas (upper half 0x0000 or 0xffff) and the
//      slot before or after it (8 bytes away) also points into .text. A
//      switch table has code pointers in every word, so it fails the delta
//      test.
// Other data pointers into unowned code are mostly switch tables whose
// function Ghidra did not finish; they are counted but left alone, because
// a function start at a case label would be wrong.
// It repeats until a pass adds nothing, then prints the counts and how many
// .text instructions are still outside any function.
//@category ColdWinter

import java.util.ArrayList;
import java.util.List;

import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.address.AddressSet;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.listing.InstructionIterator;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.mem.MemoryAccessException;
import ghidra.program.model.mem.MemoryBlock;
import ghidra.program.model.symbol.RefType;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.SourceType;

public class CreateMissingFunctions extends GhidraScript {

	MemoryBlock text;
	Memory mem;
	FunctionManager fm;

	boolean inText(long v) {
		return v >= text.getStart().getOffset() && v <= text.getEnd().getOffset() && (v & 3) == 0;
	}

	long word(Address a) {
		try {
			return mem.getInt(a) & 0xffffffffL;
		}
		catch (MemoryAccessException e) {
			return -1;
		}
	}

	// A word that points into .text at an instruction, a function or bytes
	// not yet disassembled (but not at defined data)
	boolean pointsAtCode(Address w) {
		long v = word(w);
		if (v < 0 || !inText(v)) {
			return false;
		}
		Address t = w.getNewAddress(v);
		return fm.getFunctionAt(t) != null || getInstructionAt(t) != null || getDataAt(t) == null;
	}

	boolean isDelta(long v) {
		long hi = v >>> 16;
		return v >= 0 && (hi == 0 || hi == 0xffff);
	}

	boolean create(Address a) throws Exception {
		if (fm.getFunctionAt(a) != null) {
			return false;
		}
		if (getInstructionAt(a) == null) {
			if (getDataAt(a) != null || (a.getOffset() & 3) != 0) {
				return false;
			}
			new DisassembleCommand(a, null, true).applyTo(currentProgram, monitor);
			if (getInstructionAt(a) == null) {
				return false;
			}
		}
		CreateFunctionCmd cmd = new CreateFunctionCmd(null, a, null, SourceType.DEFAULT);
		return cmd.applyTo(currentProgram, monitor) && fm.getFunctionAt(a) != null;
	}

	@Override
	protected void run() throws Exception {
		text = currentProgram.getMemory().getBlock(".text");
		mem = currentProgram.getMemory();
		fm = currentProgram.getFunctionManager();
		AddressSet textSet = new AddressSet(text.getStart(), text.getEnd());
		int fromCalls = 0, fromTaken = 0, fromVtables = 0, skipped = 0;
		for (int pass = 1; pass <= 5; pass++) {
			int added = 0;
			List<Address> targets = new ArrayList<>();
			InstructionIterator it = currentProgram.getListing().getInstructions(textSet, true);
			while (it.hasNext() && !monitor.isCancelled()) {
				Instruction ins = it.next();
				if (!ins.getFlowType().isCall()) {
					continue;
				}
				for (Address t : ins.getFlows()) {
					if (text.contains(t) && fm.getFunctionAt(t) == null) {
						targets.add(t);
					}
				}
			}
			for (Address t : targets) {
				if (create(t)) {
					fromCalls++;
					added++;
				}
			}

			// Code addresses an instruction takes as a value (callbacks passed as
			// arguments, such as the RWS class factory MakeNew functions)
			targets.clear();
			it = currentProgram.getListing().getInstructions(textSet, true);
			while (it.hasNext() && !monitor.isCancelled()) {
				for (Reference r : it.next().getReferencesFrom()) {
					RefType rt = r.getReferenceType();
					Address t = r.getToAddress();
					if (rt.isFlow() || !text.contains(t) || (t.getOffset() & 3) != 0) {
						continue;
					}
					if (fm.getFunctionContaining(t) == null) {
						targets.add(t);
					}
				}
			}
			for (Address t : targets) {
				if (getDataAt(t) == null && create(t)) {
					fromTaken++;
					added++;
				}
			}

			skipped = 0;
			for (MemoryBlock b : mem.getBlocks()) {
				if (!b.getName().startsWith(".") || b.isExecute() || !b.isInitialized()) {
					continue;
				}
				long first = (b.getStart().getOffset() + 3) & ~3L;
				for (long off = first; off + 4 <= b.getEnd().getOffset() + 1; off += 4) {
					if (monitor.isCancelled()) {
						break;
					}
					Address w = b.getStart().getNewAddress(off);
					long v = word(w);
					if (v < 0 || !inText(v)) {
						continue;
					}
					Address t = w.getNewAddress(v);
					if (fm.getFunctionContaining(t) != null ||
						(getInstructionAt(t) == null && getDataAt(t) != null)) {
						continue;
					}
					boolean vtableSlot = off - 4 >= b.getStart().getOffset() &&
						isDelta(word(w.subtract(4))) && isDelta(word(w.add(4))) &&
						((off - 8 >= b.getStart().getOffset() && pointsAtCode(w.subtract(8)) &&
							isDelta(word(w.subtract(12)))) ||
							(off + 12 <= b.getEnd().getOffset() + 1 && pointsAtCode(w.add(8))));
					if (!vtableSlot) {
						skipped++;
						continue;
					}
					if (create(t)) {
						fromVtables++;
						added++;
					}
				}
			}
			println("CreateMissingFunctions: pass " + pass + " added " + added);
			if (added == 0) {
				break;
			}
		}

		long outside = 0;
		InstructionIterator it = currentProgram.getListing().getInstructions(textSet, true);
		while (it.hasNext()) {
			if (fm.getFunctionContaining(it.next().getAddress()) == null) {
				outside++;
			}
		}
		println(String.format("CreateMissingFunctions: %d from call targets, %d from code addresses " +
			"taken by instructions, %d from vtable slots, %d other data pointers into unowned code " +
			"left alone, %d functions in total, %d .text instructions outside any function",
			fromCalls, fromTaken, fromVtables, skipped, fm.getFunctionCount(), outside));
	}
}
