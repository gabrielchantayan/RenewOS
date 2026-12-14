import { Progress } from "@base-ui/react/progress";
import type React from "react";
import "./AquaControls.css";

interface IInstallationProgressProps {
  label: string;
  value: number | null;
  complete: boolean;
}

const InstallationProgress: React.FC<IInstallationProgressProps> = ({ label, value, complete }) => {
  return (
    <Progress.Root value={complete ? 100 : value} aria-label={label}>
      <Progress.Track className="aqua-progress">
        <Progress.Indicator className="aqua-progress-fill" />
      </Progress.Track>
    </Progress.Root>
  );
};

export { InstallationProgress };
