import { cn } from "../../lib/cn";
import "./AquaControls.css";

const spokes = Array.from({ length: 12 }, (_, index) => {
  const angle = index * 30;
  return (
    <path
      key={angle}
      d="M10 1.5v4"
      transform={`rotate(${angle} 10 10)`}
      strokeOpacity={0.14 + index * 0.078}
    />
  );
});

export function Spinner({ className }: { className?: string }) {
  return (
    <svg
      aria-hidden="true"
      viewBox="0 0 20 20"
      fill="none"
      stroke="currentColor"
      strokeWidth="2"
      strokeLinecap="round"
      className={cn("aqua-spinner size-4", className)}
    >
      {spokes}
    </svg>
  );
}
