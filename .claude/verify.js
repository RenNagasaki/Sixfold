#!/usr/bin/env node
"use strict";

const { spawnSync } = require("node:child_process");
const os = require("node:os");
const path = require("node:path");

const root = path.resolve(__dirname, "..");

function jobCount() {
  const fromEnv = Number.parseInt(process.env.SIXFOLD_JOBS ?? "", 10);
  if (Number.isInteger(fromEnv) && fromEnv >= 1) {
    return fromEnv;
  }
  return Math.max(1, Math.floor(0.8 * os.cpus().length));
}

const jobs = String(jobCount());
const long = process.env.VERIFY_LEVEL !== "quick";

// swift test --num-workers only caps XCTest; Swift Testing reads this variable instead.
const swiftTestEnv = { ...process.env, SWT_EXPERIMENTAL_MAXIMUM_PARALLELIZATION_WIDTH: jobs };

const steps = [
  ["cmake configure", "cmake", ["-S", ".", "-B", "build", `-DSIXFOLD_LONG_TESTS=${long ? "ON" : "OFF"}`]],
  ["cmake build", "cmake", ["--build", "build", "-j", jobs]],
  ["ctest", "ctest", ["--test-dir", "build", "--output-on-failure", "-j", jobs]],
  ["swift build", "swift", ["build", "--build-tests", "-j", jobs]],
  ["swift test", "swift", ["test", "--skip-build", "--parallel", "--num-workers", jobs], swiftTestEnv],
  ["make-app", "tools/make-app.sh", ["debug", ".build/verify-app"]],
  ["codesign verify", "codesign", ["--verify", "--strict", ".build/verify-app/Sixfold.app"]],
];

console.log(`verify: level ${long ? "full" : "quick"}, jobs ${jobs}`);
for (const [name, command, args, env] of steps) {
  console.log(`\n== ${name}: ${command} ${args.join(" ")}`);
  const result = spawnSync(command, args, {
    cwd: root,
    stdio: "inherit",
    env: env ?? { ...process.env, SIXFOLD_JOBS: jobs },
  });
  if (result.error || result.status !== 0) {
    const code = result.status && result.status !== 0 ? result.status : 1;
    const reason = result.error ? result.error.message : result.signal ? `signal ${result.signal}` : `exit ${code}`;
    console.error(`\nverify: FAILED at step "${name}" (${reason})`);
    process.exit(code);
  }
}
console.log("\nverify: all steps green");
