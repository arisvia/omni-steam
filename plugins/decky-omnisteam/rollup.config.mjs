import commonjs from "@rollup/plugin-commonjs";
import json from "@rollup/plugin-json";
import nodeResolve from "@rollup/plugin-node-resolve";
import replace from "@rollup/plugin-replace";
import typescript from "@rollup/plugin-typescript";

// Standard Decky Loader frontend build: one ESM bundle at dist/index.js.
// react / react-dom / decky-frontend-lib are provided by the loader at
// runtime (api_version 2), so they stay external instead of being bundled.
export default {
  input: "src/index.tsx",
  output: {
    file: "dist/index.js",
    format: "esm",
    sourcemap: "inline",
  },
  external: ["react", "react-dom", "decky-frontend-lib"],
  plugins: [
    commonjs(),
    nodeResolve(),
    typescript(),
    json(),
    replace({
      preventAssignment: true,
      "process.env.NODE_ENV": JSON.stringify("production"),
    }),
  ],
};